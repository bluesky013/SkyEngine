#pragma once

#include <aurora/rhi/Device.h>
#include <cstdint>
#include <span>
#include <vector>

namespace sky::aurora {
    struct TransientAllocationItem {
        uint32_t           resourceIndex  = 0;
        bool               isImage        = false;
        TransientHeapClass heapClass      = TransientHeapClass::BUFFER;
        uint32_t           memoryTypeBits = 0;
        uint64_t           size           = 0;
        uint64_t           alignment      = 1;
        uint32_t           firstPass      = 0;
        uint32_t           lastPass       = 0;
    };

    struct TransientHeapSpec {
        TransientHeapClass heapClass      = TransientHeapClass::BUFFER;
        uint32_t           memoryTypeBits = 0;
        uint64_t           size           = 0;
        uint64_t           rawPeakBytes   = 0;
        uint64_t           alignment      = 0;
    };

    struct TransientHeapPlacement {
        uint32_t resourceIndex = 0;
        bool     isImage       = false;
        uint32_t heapIndex     = 0;
        uint64_t offset        = 0;
        uint64_t size          = 0;
    };

    struct HeapAliasDependency {
        uint32_t heapIndex    = 0;
        bool     prevIsImage  = false;
        uint32_t prevResource = 0;
        bool     nextIsImage  = false;
        uint32_t nextResource = 0;
    };

    struct TransientHeapPlan {
        std::vector<TransientHeapSpec>      heaps;
        std::vector<TransientHeapPlacement> placements;
        std::vector<HeapAliasDependency>    dependencies;
        uint64_t                            totalLogicalBytes  = 0;
        uint64_t                            totalPhysicalBytes = 0;
        uint32_t                            aliasedItems       = 0;
    };

    struct TransientHeapPlanOptions {
        uint64_t maxBlockBytes   = 64ull * 1024 * 1024;
        // When true, skip heap packing for partitions where no two items can alias in memory.
        bool requireAliasing = true;
    };

    TransientHeapClass ClassifyTransientImageHeap(const Image::Descriptor &desc) noexcept;
    // Offline Size-Descending + Best-Fit Gap 2D lifetime-offset strip packing.
    TransientHeapPlan PlanTransientHeaps(std::span<const TransientAllocationItem> items, const TransientHeapPlanOptions &options = {});
} // namespace sky::aurora
