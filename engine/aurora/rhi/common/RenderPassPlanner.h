#pragma once

#include <aurora/rdg/FrozenFrameGraph.h>
#include <cstdint>
#include <variant>
#include <vector>

namespace sky::aurora {

    struct RenderPassMergePolicy {
        bool     allowPassClustering             = true;
        bool     allowSubpassMerge               = true;
        bool     allowInputAttachments           = false;
        bool     allowDepthInputAttachment       = false;
        bool     allowIndependentOutputRemapping = true;
        bool     allowSparseColorSlots           = true;
        bool     allowTailResolveMerge           = true;
        bool     supportsMemoryless              = false;
        bool     elideDeadTransientStores        = true;
        uint32_t maxColorAttachments             = MAX_COLOR_ATTACHMENTS;
        uint32_t maxTotalAttachments             = 18;
        uint32_t maxTileColorBytesPerPixel       = 0;
    };

    struct PlannedAttachment {
        GraphImageHandle     image;
        RasterAttachmentView view;
        uint32_t             subresource      = 0;
        bool                 isDepth          = false;
        bool                 isResolve        = false;
        bool                 isReadOnly       = false;
        bool                 usedAsInput      = false;
        bool                 memoryless       = false;
        LoadOp               load             = LoadOp::DONT_CARE;
        StoreOp              store            = StoreOp::DONT_CARE;
        ClearValue           clear{};
        float                depthClear       = 1.f;
        DepthResolveMode     depthResolveMode = DepthResolveMode::UNDEFINED;
    };

    struct PlannedSubpass {
        uint32_t              logicalPass            = UINT32_MAX;
        bool                  hasColorLocalRead      = false;
        bool                  depthReadOnly          = false;
        uint32_t              depthAttachment        = UINT32_MAX;
        uint32_t              depthResolveAttachment = UINT32_MAX;
        std::vector<uint32_t> colorAttachments;
        // Parallel to colorAttachments: source index into ResolvedRasterColors, or UINT32_MAX if sparse.
        std::vector<uint32_t> colorAttachmentSources;
        std::vector<uint32_t> colorResolveAttachments;
        std::vector<uint32_t> inputAttachments;
        std::vector<uint32_t> preserveAttachments;
    };

    struct PlannedRenderPass {
        Extent2D                       extent{};
        SampleCount                    samples                = SampleCount::X1;
        uint32_t                       colorAttachmentCount   = 0;
        uint32_t                       tileColorBytesPerPixel = 0;
        std::vector<PlannedAttachment> attachments;
        std::vector<PlannedSubpass>    subpasses;
    };

    struct PlannedStep {
        bool     isRenderPass = false;
        uint32_t index        = UINT32_MAX;
    };

    struct RenderPassPlan {
        std::vector<uint32_t>              scheduledPasses;
        std::vector<FrameResourceLifetime> scheduledBufferLifetimes;
        std::vector<FrameResourceLifetime> scheduledImageLifetimes;
        std::vector<uint8_t>               memorylessImages;
        std::vector<uint8_t>               transientInputAttachmentImages;
        std::vector<PlannedRenderPass>     renderPasses;
        std::vector<PlannedStep>           steps;
        uint32_t                           mergedRenderPasses   = 0;
        uint32_t                           mergedSubpasses      = 0;
        uint32_t                           memorylessImageCount = 0;
        uint64_t                           memorylessSavedBytes = 0;
        uint32_t                           elidedStoreOps       = 0;
    };

    using RenderPassPlanResult = std::variant<FrameError, RenderPassPlan>;

    // Pure pre-acquire TBDR planner: clusters passes, merges compatible subpasses, elides dead
    // transient stores, and derives memoryless transient images before FrameTransientPool::Acquire().
    RenderPassPlanResult
    PlanRenderPasses(const FrameGraphData &data, const FrameGraphAnalysis &analysis, const RenderPassMergePolicy &policy) noexcept;

} // namespace sky::aurora
