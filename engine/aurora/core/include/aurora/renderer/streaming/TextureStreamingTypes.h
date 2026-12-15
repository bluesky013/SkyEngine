#pragma once

#include <aurora/renderer/RenderRasterData.h>
#include <aurora/renderer/RenderResourceTypes.h>
#include <aurora/rhi/Core.h>
#include <core/budget/BudgetTypes.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace sky::aurora {

    enum class ResidencyGranularity : uint8_t {
        WHOLE_TEXTURE = 0,
        PAGE          = 1,
        END
    };

    struct TextureStreamingConfig {
        uint64_t residentCapOverrideBytes  = 0;
        uint64_t fallbackResidentCapBytes  = 512ull * 1024 * 1024;
        uint64_t minResidentCapBytes       = 128ull * 1024 * 1024;
        uint64_t maxResidentCapBytes       = 0;
        uint64_t readBytesPerFrame         = 8ull * 1024 * 1024;
        float    residentFractionDiscrete  = 0.5F;
        float    residentFractionUma       = 0.25F;
        uint32_t maxConcurrentReads        = 16;
        uint32_t createsPerFrame           = 8;
        uint32_t minResidentFrames         = 30;
        uint32_t downgradeFrames           = 30;
        uint32_t unloadFrames              = 60;
        uint32_t memoryQueryIntervalFrames = 600;
        float    targetTexelsPerPixel      = 1.0F;
        float    mipBias                   = 0.0F;

        bool operator==(const TextureStreamingConfig &) const = default;
    };

    struct TextureStreamingStats {
        uint64_t             residentBytes            = 0;
        uint64_t             inFlightBytes            = 0;
        uint64_t             residentCapBytes         = 0;
        uint64_t             reclaimTargetBytes       = 0;
        uint64_t             readBytesThisFrame       = 0;
        uint64_t             budgetBytes              = 0;
        uint64_t             usageBytes               = 0;
        uint64_t             availableBytes           = 0;
        uint64_t             evictions                = 0;
        uint64_t             droppedStaleResults      = 0;
        uint64_t             deferrals                = 0;
        uint64_t             fallbackHits             = 0;
        uint64_t             upgrades                 = 0;
        uint64_t             downgrades               = 0;
        uint64_t             fullDeferrals            = 0;
        uint64_t             residentFallbackBytes    = 0;
        uint64_t             residentFullBytes        = 0;
        uint32_t             residentTextures         = 0;
        uint32_t             residentFallbackTextures = 0;
        uint32_t             residentFullTextures     = 0;
        uint32_t             pendingReads             = 0;
        uint32_t             pendingUploads           = 0;
        float                effectiveMipBias         = 0.0F;
        uint32_t             meshLodBias              = 0;
        MemoryBudgetSource   memorySource             = MemoryBudgetSource::UNAVAILABLE;
        ResidencyGranularity granularity              = ResidencyGranularity::WHOLE_TEXTURE;
    };

    struct StreamingTextureSource {
        Uuid              texture;
        RenderResourceKey key;
        uint32_t          width          = 0;
        uint32_t          height         = 0;
        uint32_t          mipLevels      = 1;
        uint32_t          fallbackMip    = 0;
        uint64_t          fullBytes      = 0;
        uint64_t          fallbackBytes  = 0;
        float             priorityWeight = 1.0F;
        float             mipBias        = 0.0F;
        bool              alwaysResident = false;
        std::function<std::variant<RendererError, RenderResourcePayload>(ResidencyLevel, uint64_t)> read;
    };

    struct TextureStreamingInstance {
        float worldUnitsPerPixel = 0.0F;
        float scaleFactor        = 1.0F;
        float screenCoverage     = 0.0F;
        bool  visible            = true;
    };

    struct TextureStreamingCandidate {
        RenderResourceKey                     key;
        uint32_t                              mipLevels         = 1;
        uint32_t                              width             = 1;
        uint32_t                              height            = 1;
        uint32_t                              fallbackMip       = 0;
        float                                 uvArea            = 0.0F;
        float                                 localSurfaceArea  = 0.0F;
        float                                 texelDensityScale = 1.0F;
        float                                 priorityWeight    = 1.0F;
        float                                 mipBias           = 0.0F;
        bool                                  alwaysResident    = false;
        bool                                  streamable        = true;
        ResidencyLevel                        pendingLevel      = ResidencyLevel::UNLOADED;
        ResidencyLevel                        residentLevel     = ResidencyLevel::UNLOADED;
        bool                                  fallbackResident  = false;
        bool                                  fullResident      = false;
        uint32_t                              residentMip       = 0;
        uint64_t                              residentBytes     = 0;
        uint64_t                              pendingBytes      = 0;
        uint64_t                              fullBytes         = 0;
        uint64_t                              fallbackBytes     = 0;
        uint64_t                              readBytes         = 0;
        uint64_t                              lastUsedFrame     = 0;
        std::vector<TextureStreamingInstance> instances;
    };

    struct TextureStreamingFrame {
        uint64_t frameIndex = 0;
    };

    struct StreamingFrameInput {
        TextureStreamingFrame                  frame;
        DeviceMemoryInfo                       memory;
        std::vector<StreamingTextureSource>    sources;
        std::vector<TextureStreamingCandidate> candidates;
        bool                                   resetSources = false;
    };

    struct ResidencyRequest {
        RenderResourceKey key;
        uint32_t          requiredMip = 0;
        uint32_t          priority    = 0;
    };

    struct ResidencyEviction {
        RenderResourceKey key;
    };

    struct TextureStreamingPlan {
        std::vector<ResidencyRequest>  requests;
        std::vector<ResidencyEviction> evictions;
        TextureStreamingStats          stats;
    };

    class ITextureResidencyBackend {
    public:
        virtual ~ITextureResidencyBackend() = default;

        virtual ResidencyGranularity  GetGranularity() const                   = 0;
        virtual bool                  Request(const ResidencyRequest &request) = 0;
        virtual void                  Release(const RenderResourceKey &key)    = 0;
        virtual void                  Tick(uint64_t frameIndex)                = 0;
        virtual TextureStreamingStats GetStats() const                         = 0;
        virtual void                  SetSources(std::span<const StreamingTextureSource>) {}
        virtual void                  ClearSources() {}
        virtual void                  Drain(std::vector<RenderResourcePayload> &, std::vector<RenderResourceKey> &, std::vector<std::string> &) {}
        virtual void                  ConfirmAdopted(const RenderResourceKey &) {}
        virtual void                  NotifyUploadFailed(const RenderResourceKey &) {}
        virtual void                  SetBudgetPool(BudgetPoolId) {}
        virtual void                  SetRequireAdoptConfirmation(bool) {}
        virtual bool                  QueryResidency(const RenderResourceKey &, ResidencyLevel &, uint64_t &, uint32_t &) const { return false; }
        virtual void                  QueryLevels(const RenderResourceKey &, bool &, bool &, uint64_t &, uint64_t &) const {}
        virtual ResidencyLevel        PendingLevel(const RenderResourceKey &) const { return ResidencyLevel::UNLOADED; }
        virtual uint64_t              PendingBytes(const RenderResourceKey &) const { return 0; }
        virtual uint64_t              TotalPendingBytes() const { return 0; }
    };

    uint64_t DeriveTextureStreamingCap(const TextureStreamingConfig &config, const DeviceMemoryInfo &memoryInfo);

} // namespace sky::aurora
