//
// Created on 2026/10/16.
//

#pragma once

#include <aurora/rdg/FrozenFrameGraph.h>
#include <common/TransientHeapPlanner.h>
#include <mutex>

namespace sky::aurora {
    class Device;

    struct FrameResourceBindings {
        // One lease pins all backing in this plan through GPU retirement; bindings are destroyed first.
        std::shared_ptr<const void> transientLease;
        std::vector<BufferPtr>      buffers;
        std::vector<FrameImageReference> images;
        // Canonical logical indices identify physical objects; native state is tracked once per backing.
        std::vector<uint32_t>                         bufferBacking, imageBacking;
        // Retained per-subresource native state for pooled transient images (e.g., D3D12_RESOURCE_STATES).
        std::vector<std::shared_ptr<std::vector<uint32_t>>> imageNativeStates;
        std::vector<std::vector<uint32_t>>                  pendingImageNativeStates;
        // Cross-descriptor physical heap aliasing metadata (indexed by logical resource index; UINT32_MAX if standalone/imported).
        std::vector<uint32_t>            bufferHeapIndex, imageHeapIndex;
        std::vector<uint8_t>             bufferHeapAliased, imageHeapAliased;
        std::vector<uint8_t>             memorylessImages;
        std::vector<Image::Descriptor>   effectiveImageDescriptors;
        std::vector<HeapAliasDependency> heapAliasDependencies;
        std::vector<CounterPtr<RefObject>> objects;
        std::shared_ptr<const void>        payload;
        // Per-frame transient memory telemetry captured at Acquire time.
        uint64_t              transientLogicalBytes  = 0;
        uint64_t              transientPhysicalBytes = 0;
        uint32_t              transientHeapBlocks    = 0;
        uint32_t              transientObjectAliases = 0;
        uint32_t              transientHeapAliases   = 0;
        TransientAliasingMode aliasingMode           = TransientAliasingMode::OBJECT;
        void                  CommitNativeStates() noexcept;
        void                  InvalidateNativeStates() noexcept;
    };
    template <class Encoder>
    struct FrameGpuPayload {
        FrameResourceBindings    resources;
        std::unique_ptr<Encoder> encoder;
    };
    struct FrameTransientPoolLimits {
        uint32_t              objects      = 1024;
        uint64_t              bytes        = 256ull * 1024 * 1024;
        TransientAliasingMode aliasingMode = TransientAliasingMode::HEAP;
    };
    struct FrameTransientPoolStats {
        uint64_t              allocations        = 0, reuses = 0, evictions = 0, aliases = 0;
        uint64_t              heapAllocations    = 0, heapReuses = 0, heapEvictions = 0, heapAliases = 0;
        uint64_t              bytes              = 0;
        uint64_t              heapBytes          = 0;
        uint64_t              logicalFrameBytes  = 0;
        uint64_t              physicalFrameBytes = 0;
        uint32_t              objects            = 0, borrowed = 0;
        uint32_t              heapBlocks         = 0, borrowedHeapBlocks = 0;
        TransientAliasingMode aliasingMode       = TransientAliasingMode::HEAP;
    };
    struct FrameTransientAcquireHints {
        std::span<const FrameResourceLifetime> bufferLifetimes;
        std::span<const FrameResourceLifetime> imageLifetimes;
        std::span<const uint8_t>               memorylessImages;
        std::span<const uint8_t>               transientInputAttachmentImages;
    };
    class FrameTransientPool final {
    public:
        explicit FrameTransientPool(Device &device, FrameTransientPoolLimits limits = {}) : device(device), limits(limits)
        {
            if (!IsValidTransientAliasingMode(this->limits.aliasingMode))
                this->limits.aliasingMode = TransientAliasingMode::HEAP;
            stats.aliasingMode = this->limits.aliasingMode;
        }
        ~FrameTransientPool() { Reset(); }
        // Called only with the matching successful semantic analysis; this allocates backing, not native access plans.
        std::variant<FrameError, FrameResourceBindings> Acquire(const FrameGraphData &,
                                                                const FrameGraphAnalysis &,
                                                                uint64_t                          deviceEpoch,
                                                                const FrameTransientAcquireHints *hints = nullptr);
        FrameTransientPoolStats                         GetStats() const;
        bool                                            SetAliasingMode(TransientAliasingMode mode) noexcept;
        TransientAliasingMode                           GetAliasingMode() const noexcept;
        void                                            Reset();

    private:
        struct Entry {
            Buffer::Descriptor                  bufferDescriptor;
            Image::Descriptor                   imageDescriptor;
            BufferPtr                           buffer;
            ImagePtr                            image;
            uint64_t                            bytes = 0, epoch = 0, lastUsedTick = 0;
            std::weak_ptr<const void>           borrower;
            std::shared_ptr<std::vector<uint32_t>> nativeStates;
        };
        struct PlacedBufferEntry {
            uint64_t           offset = 0;
            Buffer::Descriptor descriptor;
            BufferPtr          buffer;
            uint64_t           lastUsedTick = 0;
        };
        struct PlacedImageEntry {
            uint64_t                               offset = 0;
            Image::Descriptor                      descriptor;
            ImagePtr                               image;
            std::shared_ptr<std::vector<uint32_t>> nativeStates;
            uint64_t                               lastUsedTick = 0;
        };
        struct HeapBlock {
            TransientHeapClass             heapClass      = TransientHeapClass::BUFFER;
            uint32_t                       memoryTypeBits = 0;
            uint64_t                       bytes          = 0;
            uint64_t                       alignment      = 0;
            uint64_t                       epoch          = 0;
            uint64_t                       lastUsedTick   = 0;
            std::weak_ptr<const void>      borrower;
            TransientMemoryHeapPtr         heap;
            std::vector<PlacedBufferEntry> placedBuffers;
            std::vector<PlacedImageEntry>  placedImages;
            static constexpr size_t        MAX_CACHED_PLACED = 64;

            HeapBlock()                            = default;
            HeapBlock(HeapBlock &&) noexcept       = default;
            HeapBlock &operator=(HeapBlock &&) noexcept = default;
            HeapBlock(const HeapBlock &)           = delete;
            HeapBlock &operator=(const HeapBlock &) = delete;
            ~HeapBlock()
            {
                // Destroy placed resources before releasing backing heap memory.
                placedBuffers.clear();
                placedImages.clear();
                heap = {};
            }
        };
        struct RetiredResources {
            std::vector<Entry>                      entries;
            std::vector<std::unique_ptr<HeapBlock>> heapBlocks;
            std::vector<ImagePtr>                   images;
            std::vector<BufferPtr>                  buffers;
        };
        bool                                    MakeRoom(uint64_t bytes, uint64_t epoch, RetiredResources &retired);
        Device                                 &device;
        FrameTransientPoolLimits                limits;
        mutable std::mutex                      mutex;
        std::vector<Entry>                      entries;
        std::vector<std::unique_ptr<HeapBlock>> heapBlocks;
        FrameTransientPoolStats                 stats;
        uint64_t                                useTick = 0;
    };
} // namespace sky::aurora
