//
// Created on 2026/12/13.
//

#include "common/FrameObjectCache.h"
#include "common/TransientHeapPlanner.h"
#include <algorithm>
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
