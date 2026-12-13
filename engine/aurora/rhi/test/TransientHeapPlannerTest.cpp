//
// Created on 2026/12/13.
//

#include "common/FrameObjectCache.h"
#include "common/FrameTransientPool.h"
#include "common/TransientHeapPlanner.h"
#include <algorithm>
#include <aurora/rhi/Device.h>
#include <gtest/gtest.h>
#include <memory>

using namespace sky::aurora;

namespace {
    TransientAllocationItem MakeItem(uint32_t           id,
                                     bool               isImage,
                                     TransientHeapClass heapClass,
                                     uint64_t           size,
                                     uint64_t           alignment,
                                     uint32_t           firstPass,
                                     uint32_t           lastPass,
                                     uint32_t           memBits = 0x1u)
    {
        TransientAllocationItem item;
        item.resourceIndex  = id;
        item.isImage        = isImage;
        item.heapClass      = heapClass;
        item.memoryTypeBits = memBits;
        item.size           = size;
        item.alignment      = alignment;
        item.firstPass      = firstPass;
        item.lastPass       = lastPass;
        return item;
    }

    const TransientHeapPlacement *FindPlacement(const TransientHeapPlan &plan, uint32_t resourceIndex, bool isImage)
    {
        for (const auto &placement : plan.placements) {
            if (placement.resourceIndex == resourceIndex && placement.isImage == isImage)
                return &placement;
        }
        return nullptr;
    }

    bool HasDependency(const TransientHeapPlan &plan, uint32_t prevResource, bool prevIsImage, uint32_t nextResource, bool nextIsImage)
    {
        for (const auto &dep : plan.dependencies) {
            if (dep.prevResource == prevResource && dep.prevIsImage == prevIsImage && dep.nextResource == nextResource &&
                dep.nextIsImage == nextIsImage)
                return true;
        }
        return false;
    }
} // namespace

TEST(TransientHeapPlanner, SizeDescendingBestFitGapSelectsTightestGap)
{
    // A: [0, 1] 1 MiB, B: [2, 5] 1 MiB, C: [0, 5] 2 MiB (active whole frame), D: [2, 4] 512 KiB.
    // Sorted by size desc: C (2 MiB, [0,5]) -> offset 0; A (1 MiB, [0,1]) -> offset 2 MiB;
    // B (1 MiB, [2,5]) -> aliases A at offset 2 MiB; D (512 KiB, [2,4]) -> offset 3 MiB.
    // Let's also test explicit Best-Fit Gap choice:
    // Fixed anchors at pass [0, 5]:
    //   Anchor0: 2 MiB at [0, 2 MiB)
    //   Gap1 of 1 MiB occupied during [0, 1] by X (1 MiB) -> free for [2, 5]
    //   Anchor1: 2 MiB at [3 MiB, 5 MiB)
    //   Gap2 of 512 KiB occupied during [0, 1] by Y (512 KiB) -> free for [2, 5]
    // New item Z (512 KiB, [2, 5]) MUST pick the 512 KiB gap (tighter fit) instead of the 1 MiB gap!
    constexpr uint64_t KiB = 1024ull;
    constexpr uint64_t MiB = 1024ull * 1024ull;
    const std::vector<TransientAllocationItem> items = {
        MakeItem(0, true, TransientHeapClass::TEXTURE_RT_DS, 4 * MiB, 64 * KiB, 0, 5), // [0, 4M)
        MakeItem(1, true, TransientHeapClass::TEXTURE_RT_DS, 2 * MiB, 64 * KiB, 0, 1), // [4M, 6M)
        MakeItem(2, true, TransientHeapClass::TEXTURE_RT_DS, 3 * MiB, 64 * KiB, 0, 5), // [6M, 9M)
        MakeItem(3, true, TransientHeapClass::TEXTURE_RT_DS, 1 * MiB, 64 * KiB, 0, 1), // [9M, 10M)
        MakeItem(4, true, TransientHeapClass::TEXTURE_RT_DS, 2 * MiB, 64 * KiB, 0, 5), // [10M, 12M)
        MakeItem(5, true, TransientHeapClass::TEXTURE_RT_DS, 1 * MiB, 64 * KiB, 2, 5), // fits tightly in [9M, 10M) (gap 1M vs 2M)
        MakeItem(6, true, TransientHeapClass::TEXTURE_RT_DS, 2 * MiB, 64 * KiB, 2, 5), // fits tightly in [4M, 6M)
    };
    const auto plan = PlanTransientHeaps(items, {.maxBlockBytes = 64 * MiB, .requireAliasing = true});
    ASSERT_EQ(plan.heaps.size(), 1u);
    ASSERT_EQ(plan.placements.size(), items.size());
    EXPECT_EQ(plan.heaps[0].rawPeakBytes, 12 * MiB);
    EXPECT_EQ(plan.totalLogicalBytes, 15 * MiB);
    EXPECT_LT(plan.heaps[0].rawPeakBytes, plan.totalLogicalBytes);

    const auto *p3 = FindPlacement(plan, 3, true);
    const auto *p5 = FindPlacement(plan, 5, true);
    const auto *p1 = FindPlacement(plan, 1, true);
    const auto *p6 = FindPlacement(plan, 6, true);
    ASSERT_TRUE(p3 && p5 && p1 && p6);
    EXPECT_EQ(p5->offset, p3->offset);
    EXPECT_EQ(p6->offset, p1->offset);
    EXPECT_TRUE(HasDependency(plan, 3, true, 5, true));
    EXPECT_TRUE(HasDependency(plan, 1, true, 6, true));
}

TEST(TransientHeapPlanner, MinimalCoveringDependenciesAndPartialSplit)
{
    // A: [0, 1] 1 MiB, B: [2, 3] 512 KiB (aliases first half of A), C: [4, 5] 1 MiB (aliases both B and upper half of A),
    // D: [6, 7] 1 MiB (aliases C completely -> must depend ONLY on C, NOT on A or B!).
    constexpr uint64_t KiB = 1024ull;
    constexpr uint64_t MiB = 1024ull * 1024ull;
    const std::vector<TransientAllocationItem> items = {
        MakeItem(10, true, TransientHeapClass::TEXTURE_RT_DS, 1 * MiB, 64 * KiB, 0, 1),
        MakeItem(11, true, TransientHeapClass::TEXTURE_RT_DS, 512 * KiB, 64 * KiB, 2, 3),
        MakeItem(12, true, TransientHeapClass::TEXTURE_RT_DS, 1 * MiB, 64 * KiB, 4, 5),
        MakeItem(13, true, TransientHeapClass::TEXTURE_RT_DS, 1 * MiB, 64 * KiB, 6, 7),
    };
    const auto plan = PlanTransientHeaps(items);
    ASSERT_EQ(plan.heaps.size(), 1u);
    EXPECT_EQ(plan.heaps[0].rawPeakBytes, 1 * MiB);

    // B depends on A.
    EXPECT_TRUE(HasDependency(plan, 10, true, 11, true));
    // C depends on BOTH B (lower 512 KiB) and A (upper 512 KiB).
    EXPECT_TRUE(HasDependency(plan, 11, true, 12, true));
    EXPECT_TRUE(HasDependency(plan, 10, true, 12, true));
    // D depends ONLY on C (C fully covers [0, 1 MiB)).
    EXPECT_TRUE(HasDependency(plan, 12, true, 13, true));
    EXPECT_FALSE(HasDependency(plan, 10, true, 13, true));
    EXPECT_FALSE(HasDependency(plan, 11, true, 13, true));
}

TEST(TransientHeapPlanner, PartitionsDisjointHeapClassesAndMemoryTypeBitsAndSkipsNonAliasing)
{
    constexpr uint64_t KiB = 1024ull;
    constexpr uint64_t MiB = 1024ull * 1024ull;
    const std::vector<TransientAllocationItem> items = {
        // Two non-overlapping RT_DS with memBits=0x1 -> aliases into 1 heap.
        MakeItem(0, true, TransientHeapClass::TEXTURE_RT_DS, 2 * MiB, 64 * KiB, 0, 1, 0x1u),
        MakeItem(1, true, TransientHeapClass::TEXTURE_RT_DS, 2 * MiB, 64 * KiB, 2, 3, 0x1u),
        // Two non-overlapping RT_DS with memBits=0x2 -> separate heap because memoryTypeBits disjoint.
        MakeItem(2, true, TransientHeapClass::TEXTURE_RT_DS, 2 * MiB, 64 * KiB, 0, 1, 0x2u),
        MakeItem(3, true, TransientHeapClass::TEXTURE_RT_DS, 2 * MiB, 64 * KiB, 2, 3, 0x2u),
        // Two overlapping NON_RT -> cannot alias; requireAliasing=true skips creating a heap!
        MakeItem(4, true, TransientHeapClass::TEXTURE_NON_RT, 2 * MiB, 64 * KiB, 0, 3, 0x1u),
        MakeItem(5, true, TransientHeapClass::TEXTURE_NON_RT, 2 * MiB, 64 * KiB, 1, 2, 0x1u),
        // Two non-overlapping BUFFER -> separate BUFFER heap.
        MakeItem(6, false, TransientHeapClass::BUFFER, 1 * MiB, 256, 0, 1, 0x1u),
        MakeItem(7, false, TransientHeapClass::BUFFER, 1 * MiB, 256, 2, 3, 0x1u),
    };
    const auto plan = PlanTransientHeaps(items, {.maxBlockBytes = 64 * MiB, .requireAliasing = true});
    ASSERT_EQ(plan.heaps.size(), 3u);
    EXPECT_EQ(FindPlacement(plan, 4, true), nullptr);
    EXPECT_EQ(FindPlacement(plan, 5, true), nullptr);
    const auto *p0 = FindPlacement(plan, 0, true);
    const auto *p1 = FindPlacement(plan, 1, true);
    const auto *p2 = FindPlacement(plan, 2, true);
    const auto *p3 = FindPlacement(plan, 3, true);
    const auto *p6 = FindPlacement(plan, 6, false);
    const auto *p7 = FindPlacement(plan, 7, false);
    ASSERT_TRUE(p0 && p1 && p2 && p3 && p6 && p7);
    EXPECT_EQ(p0->heapIndex, p1->heapIndex);
    EXPECT_EQ(p2->heapIndex, p3->heapIndex);
    EXPECT_EQ(p6->heapIndex, p7->heapIndex);
    EXPECT_NE(p0->heapIndex, p2->heapIndex);
    EXPECT_NE(p0->heapIndex, p6->heapIndex);
    EXPECT_NE(p2->heapIndex, p6->heapIndex);

    // Determinism check.
    const auto repeat = PlanTransientHeaps(items, {.maxBlockBytes = 64 * MiB, .requireAliasing = true});
    ASSERT_EQ(repeat.heaps.size(), plan.heaps.size());
    ASSERT_EQ(repeat.placements.size(), plan.placements.size());
    ASSERT_EQ(repeat.dependencies.size(), plan.dependencies.size());
    for (size_t i = 0; i < plan.placements.size(); ++i) {
        EXPECT_EQ(repeat.placements[i].resourceIndex, plan.placements[i].resourceIndex);
        EXPECT_EQ(repeat.placements[i].heapIndex, plan.placements[i].heapIndex);
        EXPECT_EQ(repeat.placements[i].offset, plan.placements[i].offset);
    }
}

TEST(TransientHeapPlanner, ClassifiesImageHeapBucketsAndHonorsAlignment)
{
    Image::Descriptor desc;
    desc.format = PixelFormat::RGBA8_UNORM;
    desc.extent = {64, 64, 1};
    desc.usage  = ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::STORAGE;
    EXPECT_EQ(ClassifyTransientImageHeap(desc), TransientHeapClass::TEXTURE_NON_RT);

    desc.usage = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
    EXPECT_EQ(ClassifyTransientImageHeap(desc), TransientHeapClass::TEXTURE_RT_DS);

    desc.usage = ImageUsageFlagBit::DEPTH_STENCIL;
    EXPECT_EQ(ClassifyTransientImageHeap(desc), TransientHeapClass::TEXTURE_RT_DS);

    desc.samples = SampleCount::X4;
    EXPECT_EQ(ClassifyTransientImageHeap(desc), TransientHeapClass::TEXTURE_MSAA);

    // Odd alignment check: 130 KiB item + 256 KiB aligned item in overlapping lifetimes.
    constexpr uint64_t KiB = 1024ull;
    const std::vector<TransientAllocationItem> items = {
        MakeItem(0, true, TransientHeapClass::TEXTURE_RT_DS, 512 * KiB, 256 * KiB, 0, 2),
        MakeItem(1, true, TransientHeapClass::TEXTURE_RT_DS, 130 * KiB, 64 * KiB, 0, 2),
        MakeItem(2, true, TransientHeapClass::TEXTURE_RT_DS, 256 * KiB, 256 * KiB, 0, 2),
        MakeItem(3, true, TransientHeapClass::TEXTURE_RT_DS, 512 * KiB, 256 * KiB, 3, 4),
    };
    const auto plan = PlanTransientHeaps(items);
    ASSERT_EQ(plan.heaps.size(), 1u);
    for (const auto &p : plan.placements) {
        const auto align = items[p.resourceIndex].alignment;
        EXPECT_EQ(p.offset % align, 0u);
    }
}

TEST(FrameObjectCache, StatsAndEvictionDestructionOutsideLock)
{
    struct ProbeValue {
        std::shared_ptr<int> token;
    };
    FrameObjectCache<uint32_t, ProbeValue> cache(2);
    bool                                   reentered = false;
    auto                                   makeValue = [&](int id) {
        return ProbeValue{std::shared_ptr<int>(new int(id), [&](int *ptr) {
            // Re-entering GetStats() inside destructor proves eviction destroys outside cache mutex.
            const auto stats = cache.GetStats();
            reentered        = stats.entries <= 2u;
            delete ptr;
        })};
    };

    ASSERT_TRUE(std::holds_alternative<ProbeValue>(cache.Acquire(1u, [&]() -> std::variant<FrameError, ProbeValue> { return makeValue(1); })));
    ASSERT_TRUE(std::holds_alternative<ProbeValue>(cache.Acquire(2u, [&]() -> std::variant<FrameError, ProbeValue> { return makeValue(2); })));
    ASSERT_TRUE(std::holds_alternative<ProbeValue>(cache.Acquire(1u, [&]() -> std::variant<FrameError, ProbeValue> { return makeValue(99); })));
    // Evicts key 2 (LRU) while key 1 stays hot.
    ASSERT_TRUE(std::holds_alternative<ProbeValue>(cache.Acquire(3u, [&]() -> std::variant<FrameError, ProbeValue> { return makeValue(3); })));

    EXPECT_TRUE(reentered);
    const auto stats = cache.GetStats();
    EXPECT_EQ(stats.hits, 1u);
    EXPECT_EQ(stats.misses, 3u);
    EXPECT_EQ(stats.evictions, 1u);
    EXPECT_EQ(stats.entries, 2u);
}

TEST(FrameTransientPool, MultiHeapEvictionPreservesBlockPointersAndDestroysOutsideLock)
{
    struct MockHeap final : TransientMemoryHeap {
        Device                      *device     = nullptr;
        TransientHeapClass           heapClass  = TransientHeapClass::BUFFER;
        uint64_t                     size       = 0;
        uint64_t                     alignment  = 1;
        uint32_t                     memBits    = 1;
        FrameTransientPool          *pool       = nullptr;
        bool                        *reentered  = nullptr;
        uint32_t                    *destroyed  = nullptr;

        ~MockHeap() override
        {
            if (destroyed)
                ++(*destroyed);
            if (pool && reentered) {
                // Calling GetStats() inside heap teardown proves eviction runs outside pool mutex.
                (void)pool->GetStats();
                *reentered = true;
            }
        }
        Device            *GetDevice() const noexcept override { return device; }
        TransientHeapClass GetHeapClass() const noexcept override { return heapClass; }
        uint64_t           GetSize() const noexcept override { return size; }
        uint64_t           GetAlignment() const noexcept override { return alignment; }
        uint32_t           GetMemoryTypeBits() const noexcept override { return memBits; }
    };

    struct MockBuffer final : Buffer {
        Device                *device = nullptr;
        Descriptor             desc;
        TransientMemoryHeapPtr heap;
        explicit MockBuffer(Device *dev, const Descriptor &d, TransientMemoryHeap *h = nullptr) : device(dev), desc(d), heap(h) {}
        const Device     *GetDevice() const noexcept override { return device; }
        uint64_t          GetSize() const override { return desc.size; }
        const Descriptor &GetDescriptor() const override { return desc; }
        uint8_t          *Map() override { return nullptr; }
    };

    struct MockImage final : Image {
        Device                *device = nullptr;
        Descriptor             desc;
        TransientMemoryHeapPtr heap;
        explicit MockImage(Device *dev, const Descriptor &d, TransientMemoryHeap *h = nullptr) : device(dev), desc(d), heap(h) {}
        const Device     *GetDevice() const noexcept override { return device; }
        const Descriptor &GetDescriptor() const noexcept override { return desc; }
        uint64_t          GetMipLayerCount() const noexcept override { return uint64_t(desc.mipLevels) * desc.arrayLayers; }
    };

    struct MockAliasingDevice final : Device {
        FrameTransientPool *pool      = nullptr;
        bool                reentered = false;
        uint32_t            destroyed = 0;

        MockAliasingDevice() { capability.supportsTransientHeapAliasing = true; }
        API             GetAPI() const override { return API::VULKAN; }
        void            WaitIdle() const override {}
        Fence          *CreateFence(const Fence::Descriptor &) override { return nullptr; }
        Semaphore      *CreateSema(const Semaphore::Descriptor &) override { return nullptr; }
        Buffer         *CreateBuffer(const Buffer::Descriptor &d) override { return new MockBuffer(this, d); }
        Image          *CreateImage(const Image::Descriptor &d) override { return new MockImage(this, d); }
        Sampler        *CreateSampler(const Sampler::Descriptor &) override { return nullptr; }
        ResourceGroup  *CreateResourceGroup(const ResourceGroup::Descriptor &) override { return nullptr; }
        DescriptorHeap *CreateDescriptorHeap(const DescriptorHeap::Descriptor &) override { return nullptr; }
        SwapChain      *CreateSwapChain(const SwapChain::Descriptor &) override { return nullptr; }
        ShaderFunction *CreateShaderFunction(const ShaderFunction::Descriptor &) override { return nullptr; }
        Shader         *CreateShader(const Shader::Descriptor &) override { return nullptr; }
        GraphicsPipeline *CreatePipelineState(const GraphicsPipeline::Descriptor &) override { return nullptr; }
        ComputePipeline  *CreatePipelineState(const ComputePipeline::Descriptor &) override { return nullptr; }
        PixelFormatFeatureFlags GetFormatFeatureFlags(PixelFormat) const override { return {}; }
        DeviceFrameContext     *CreateFrameContext(const DeviceFrameContextInitInfo &) override { return nullptr; }
        DirectFrameContext     *CreateDirectFrameContext(const DeviceFrameContextInitInfo &) override { return nullptr; }
        Queue                  *GetQueue(QueueType) override { return nullptr; }
        CommandPool            *CreateCommandPool(QueueType) override { return nullptr; }
        bool                    OnInit(const DeviceInit &) override { return true; }
        void                    UpdateDeviceCaps() override {}

        TransientMemoryRequirements GetTransientBufferMemoryRequirements(const Buffer::Descriptor &d) const override
        {
            return {d.size, 256, 1u, d.memory == MemoryType::GPU_ONLY && d.size > 0};
        }
        TransientMemoryRequirements GetTransientImageMemoryRequirements(const Image::Descriptor &d) const override
        {
            const uint64_t bytes = uint64_t(d.extent.width) * d.extent.height * 4;
            return {bytes, 65536, 1u, d.memory == MemoryType::GPU_ONLY && bytes > 0};
        }
        TransientMemoryHeap *CreateTransientHeap(TransientHeapClass cls, uint64_t sz, uint64_t align, uint32_t bits) override
        {
            auto *h      = new MockHeap();
            h->device    = this;
            h->heapClass = cls;
            h->size      = sz;
            h->alignment = align;
            h->memBits   = bits;
            h->pool      = pool;
            h->reentered = &reentered;
            h->destroyed = &destroyed;
            return h;
        }
        Buffer *CreateAliasingBuffer(TransientMemoryHeap &heap, uint64_t, const Buffer::Descriptor &d) override
        {
            return new MockBuffer(this, d, &heap);
        }
        Image *CreateAliasingImage(TransientMemoryHeap &heap, uint64_t, const Image::Descriptor &d) override
        {
            return new MockImage(this, d, &heap);
        }
    };

    constexpr uint64_t KiB = 1024ull;
    MockAliasingDevice device;
    // Budget fits exactly 2 x 256 KiB heap blocks so allocating a 3rd block evicts block 0 mid-Acquire.
    FrameTransientPool pool(device, {.objects = 16, .bytes = 512 * KiB, .aliasingMode = TransientAliasingMode::HEAP});
    device.pool = &pool;

    // Frame 1: allocate and expire one 256 KiB BUFFER heap block at heapBlocks[0].
    {
        FrameGraphData     data;
        FrameGraphAnalysis analysis;
        for (uint32_t i = 0; i < 2; ++i) {
            FrameGraphBuffer buf;
            buf.size      = (i == 0 ? 192 : 160) * KiB;
            buf.transient = Buffer::Descriptor{buf.size, BufferUsageFlagBit::STORAGE, MemoryType::GPU_ONLY};
            data.buffers.push_back(buf);
            analysis.usedBuffers.push_back(i);
            analysis.bufferLifetimes.push_back({i * 2, i * 2 + 1});
        }
        auto acquired = pool.Acquire(data, analysis, 1);
        ASSERT_TRUE(std::holds_alternative<FrameResourceBindings>(acquired));
        const auto &b = std::get<FrameResourceBindings>(acquired);
        EXPECT_EQ(b.transientHeapBlocks, 1u);
    }

    // Frame 2: acquire 2 disjoint 256 KiB image heaps (TEXTURE_RT_DS + TEXTURE_NON_RT) in one Acquire().
    // Block h=0 occupies heapBlocks[1]; block h=1 triggers MakeRoom, erasing heapBlocks[0] while h=0 is held.
    {
        FrameGraphData     data;
        FrameGraphAnalysis analysis;
        auto               addImg = [&](uint32_t w, uint32_t h, ImageUsageFlags usage, uint32_t first, uint32_t last) {
            FrameGraphImage img;
            img.transient             = true;
            img.initial               = ImageLayout::UNDEFINED;
            img.final                 = ImageLayout::GENERAL;
            img.descriptor.format     = PixelFormat::RGBA8_UNORM;
            img.descriptor.extent     = {w, h, 1};
            img.descriptor.usage      = usage;
            img.descriptor.memory     = MemoryType::GPU_ONLY;
            const uint32_t idx        = static_cast<uint32_t>(data.images.size());
            data.images.push_back(img);
            analysis.usedImages.push_back(idx);
            analysis.imageLifetimes.push_back({first, last});
        };
        // Partition A (TEXTURE_RT_DS): two non-overlapping different-extent images -> 1 x 256 KiB heap.
        addImg(256, 192, ImageUsageFlagBit::RENDER_TARGET, 0, 1);
        addImg(256, 160, ImageUsageFlagBit::RENDER_TARGET, 2, 3);
        // Partition B (TEXTURE_NON_RT): two non-overlapping different-extent images -> 1 x 256 KiB heap.
        addImg(256, 192, ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::STORAGE, 0, 1);
        addImg(256, 160, ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::STORAGE, 2, 3);

        auto acquired = pool.Acquire(data, analysis, 1);
        ASSERT_TRUE(std::holds_alternative<FrameResourceBindings>(acquired));
        const auto &b = std::get<FrameResourceBindings>(acquired);
        ASSERT_EQ(b.transientHeapBlocks, 2u);
        ASSERT_EQ(b.images.size(), 4u);
        for (uint32_t i = 0; i < 4; ++i)
            ASSERT_TRUE(b.images[i]);
        auto *img0 = static_cast<MockImage *>(b.images[0].Get());
        auto *img1 = static_cast<MockImage *>(b.images[1].Get());
        auto *img2 = static_cast<MockImage *>(b.images[2].Get());
        auto *img3 = static_cast<MockImage *>(b.images[3].Get());
        ASSERT_TRUE(img0->heap && img1->heap && img2->heap && img3->heap);
        EXPECT_EQ(img0->heap.Get(), img1->heap.Get());
        EXPECT_EQ(img2->heap.Get(), img3->heap.Get());
        EXPECT_NE(img0->heap.Get(), img2->heap.Get());
        EXPECT_EQ(img0->heap->GetHeapClass(), TransientHeapClass::TEXTURE_RT_DS);
        EXPECT_EQ(img2->heap->GetHeapClass(), TransientHeapClass::TEXTURE_NON_RT);
    }
    EXPECT_EQ(device.destroyed, 1u);
    EXPECT_TRUE(device.reentered);
    EXPECT_EQ(pool.GetStats().heapEvictions, 1u);
}
