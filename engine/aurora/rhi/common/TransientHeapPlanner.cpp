#include <common/TransientHeapPlanner.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace sky::aurora {
    namespace {
        struct ByteInterval {
            uint64_t start = 0;
            uint64_t end   = 0;
        };

        struct PlacedEntry {
            size_t   itemIndex = 0;
            uint64_t offset    = 0;
            uint64_t end       = 0;
            uint32_t firstPass = 0;
            uint32_t lastPass  = 0;
        };

        struct OpenBlock {
            TransientHeapClass       heapClass      = TransientHeapClass::BUFFER;
            uint32_t                 memoryTypeBits = 0;
            uint64_t                 highWater      = 0;
            uint64_t                 maxAlignment   = 1;
            uint64_t                 sumItemBytes   = 0;
            std::vector<PlacedEntry> placed;
        };

        constexpr uint64_t kKiB = 1024ull;
        constexpr uint64_t kMiB = 1024ull * 1024ull;

        bool AlignUpChecked(uint64_t value, uint64_t alignment, uint64_t &out) noexcept
        {
            const uint64_t align = alignment ? alignment : 1;
            const uint64_t rem   = value % align;
            if (!rem) {
                out = value;
                return true;
            }
            const uint64_t add = align - rem;
            if (value > std::numeric_limits<uint64_t>::max() - add)
                return false;
            out = value + add;
            return true;
        }

        bool LifetimesOverlap(uint32_t firstA, uint32_t lastA, uint32_t firstB, uint32_t lastB) noexcept
        {
            return firstA <= lastB && firstB <= lastA;
        }

        uint64_t BucketHeapSize(TransientHeapClass heapClass, uint64_t rawPeak, uint64_t maxAlignment) noexcept
        {
            uint64_t granularity = 64 * kKiB;
            if (heapClass == TransientHeapClass::TEXTURE_MSAA)
                granularity = 4 * kMiB;
            else if (rawPeak > 16 * kMiB)
                granularity = 1 * kMiB;
            else if (rawPeak > 1 * kMiB)
                granularity = 256 * kKiB;
            granularity = std::max(granularity, maxAlignment ? maxAlignment : 1);
            uint64_t bucketed = 0;
            return AlignUpChecked(rawPeak, granularity, bucketed) ? bucketed : rawPeak;
        }

        struct CandidateFit {
            bool     valid        = false;
            bool     reusesGap    = false;
            uint64_t offset       = 0;
            uint64_t waste        = std::numeric_limits<uint64_t>::max();
            uint64_t newHighWater = 0;
        };

        CandidateFit FindBestFitInBlock(const OpenBlock &block, const TransientAllocationItem &item, uint64_t maxBlockBytes)
        {
            std::vector<ByteInterval> occupied;
            occupied.reserve(block.placed.size());
            for (const auto &entry : block.placed)
                if (LifetimesOverlap(entry.firstPass, entry.lastPass, item.firstPass, item.lastPass))
                    occupied.push_back({entry.offset, entry.end});

            std::sort(occupied.begin(), occupied.end(), [](const ByteInterval &a, const ByteInterval &b) {
                return a.start != b.start ? a.start < b.start : a.end < b.end;
            });

            std::vector<ByteInterval> merged;
            merged.reserve(occupied.size());
            for (const auto &iv : occupied) {
                if (merged.empty() || iv.start > merged.back().end)
                    merged.push_back(iv);
                else
                    merged.back().end = std::max(merged.back().end, iv.end);
            }

            CandidateFit best;
            const auto   considerGap = [&](uint64_t gapStart, uint64_t gapEnd) {
                uint64_t aligned = 0;
                if (!AlignUpChecked(gapStart, item.alignment, aligned))
                    return;
                if (aligned > std::numeric_limits<uint64_t>::max() - item.size)
                    return;
                const uint64_t end = aligned + item.size;
                if (end > gapEnd)
                    return;
                const uint64_t waste = gapEnd - end;
                if (!best.valid || !best.reusesGap || waste < best.waste || (waste == best.waste && aligned < best.offset))
                    best = {true, true, aligned, waste, block.highWater};
            };

            uint64_t cursor = 0;
            for (const auto &iv : merged) {
                if (cursor < iv.start)
                    considerGap(cursor, iv.start);
                cursor = std::max(cursor, iv.end);
            }
            if (cursor < block.highWater)
                considerGap(cursor, block.highWater);
            if (best.valid)
                return best;

            uint64_t tailAligned = 0;
            if (!AlignUpChecked(cursor, item.alignment, tailAligned))
                return {};
            if (tailAligned > std::numeric_limits<uint64_t>::max() - item.size)
                return {};
            const uint64_t tailEnd      = tailAligned + item.size;
            const uint64_t newHighWater = std::max(block.highWater, tailEnd);
            const uint64_t blockLimit   = std::max(maxBlockBytes, item.size);
            if (newHighWater > blockLimit)
                return {};
            return {true, false, tailAligned, 0, newHighWater};
        }

        void SubtractInterval(std::vector<ByteInterval> &ranges, uint64_t cutStart, uint64_t cutEnd)
        {
            std::vector<ByteInterval> next;
            next.reserve(ranges.size() + 1);
            for (const auto &r : ranges) {
                if (cutEnd <= r.start || cutStart >= r.end) {
                    next.push_back(r);
                    continue;
                }
                if (cutStart > r.start)
                    next.push_back({r.start, cutStart});
                if (cutEnd < r.end)
                    next.push_back({cutEnd, r.end});
            }
            ranges = std::move(next);
        }

        bool IntersectsAny(const std::vector<ByteInterval> &ranges, uint64_t start, uint64_t end) noexcept
        {
            for (const auto &r : ranges)
                if (start < r.end && r.start < end)
                    return true;
            return false;
        }
    } // namespace

    TransientHeapClass ClassifyTransientImageHeap(const Image::Descriptor &desc) noexcept
    {
        if (desc.samples != SampleCount::X1)
            return TransientHeapClass::TEXTURE_MSAA;
        if (desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET) || desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
            return TransientHeapClass::TEXTURE_RT_DS;
        return TransientHeapClass::TEXTURE_NON_RT;
    }

    TransientHeapPlan PlanTransientHeaps(std::span<const TransientAllocationItem> items, const TransientHeapPlanOptions &options)
    {
        TransientHeapPlan plan;
        if (items.empty())
            return plan;

        struct Partition {
            TransientHeapClass  heapClass      = TransientHeapClass::BUFFER;
            uint32_t            memoryTypeBits = 0;
            std::vector<size_t> indices;
        };
        std::vector<Partition> partitions;
        for (size_t i = 0; i < items.size(); ++i) {
            const auto &item = items[i];
            if (!item.size || static_cast<uint8_t>(item.heapClass) >= static_cast<uint8_t>(TransientHeapClass::END))
                continue;
            Partition *target = nullptr;
            for (auto &part : partitions) {
                if (part.heapClass != item.heapClass)
                    continue;
                if (item.memoryTypeBits == 0 && part.memoryTypeBits == 0) {
                    target = &part;
                    break;
                }
                if (item.memoryTypeBits != 0 && part.memoryTypeBits != 0 && (part.memoryTypeBits & item.memoryTypeBits) != 0) {
                    part.memoryTypeBits &= item.memoryTypeBits;
                    target = &part;
                    break;
                }
            }
            if (!target) {
                partitions.push_back({item.heapClass, item.memoryTypeBits, {}});
                target = &partitions.back();
            }
            target->indices.push_back(i);
        }

        for (auto &part : partitions) {
            if (options.requireAliasing) {
                bool hasDisjointPair = false;
                for (size_t a = 0; a < part.indices.size() && !hasDisjointPair; ++a) {
                    const auto &ia = items[part.indices[a]];
                    for (size_t b = a + 1; b < part.indices.size(); ++b) {
                        const auto &ib = items[part.indices[b]];
                        if (!LifetimesOverlap(ia.firstPass, ia.lastPass, ib.firstPass, ib.lastPass)) {
                            hasDisjointPair = true;
                            break;
                        }
                    }
                }
                if (!hasDisjointPair)
                    continue;
            }

            // Deterministic Size-Descending, Lifetime-Span-Descending, FirstPass-Ascending order.
            std::stable_sort(part.indices.begin(), part.indices.end(), [&](size_t a, size_t b) {
                const auto &ia = items[a];
                const auto &ib = items[b];
                if (ia.size != ib.size)
                    return ia.size > ib.size;
                const uint32_t spanA = ia.lastPass >= ia.firstPass ? ia.lastPass - ia.firstPass : 0;
                const uint32_t spanB = ib.lastPass >= ib.firstPass ? ib.lastPass - ib.firstPass : 0;
                if (spanA != spanB)
                    return spanA > spanB;
                if (ia.firstPass != ib.firstPass)
                    return ia.firstPass < ib.firstPass;
                if (ia.isImage != ib.isImage)
                    return ia.isImage > ib.isImage;
                return ia.resourceIndex < ib.resourceIndex;
            });

            std::vector<OpenBlock> blocks;
            for (const size_t idx : part.indices) {
                const auto &item       = items[idx];
                const auto  align      = item.alignment ? item.alignment : 1;
                size_t      chosenBlk  = blocks.size();
                CandidateFit chosenFit = {};

                for (size_t b = 0; b < blocks.size(); ++b) {
                    const auto fit = FindBestFitInBlock(blocks[b], item, options.maxBlockBytes);
                    if (!fit.valid)
                        continue;
                    const bool better =
                        !chosenFit.valid || (fit.reusesGap && !chosenFit.reusesGap) ||
                        (fit.reusesGap && chosenFit.reusesGap &&
                         (fit.waste < chosenFit.waste || (fit.waste == chosenFit.waste && fit.offset < chosenFit.offset))) ||
                        (!fit.reusesGap && !chosenFit.reusesGap && fit.newHighWater < chosenFit.newHighWater);
                    if (better) {
                        chosenBlk = b;
                        chosenFit = fit;
                    }
                }

                if (chosenBlk == blocks.size()) {
                    OpenBlock created;
                    created.heapClass      = part.heapClass;
                    created.memoryTypeBits = part.memoryTypeBits;
                    created.highWater      = item.size;
                    created.maxAlignment   = align;
                    created.sumItemBytes   = item.size;
                    created.placed.push_back({idx, 0, item.size, item.firstPass, item.lastPass});
                    blocks.push_back(std::move(created));
                } else {
                    auto &blk = blocks[chosenBlk];
                    blk.highWater    = chosenFit.newHighWater;
                    blk.maxAlignment = std::max(blk.maxAlignment, align);
                    blk.sumItemBytes += item.size;
                    blk.placed.push_back({idx, chosenFit.offset, chosenFit.offset + item.size, item.firstPass, item.lastPass});
                }
            }

            for (auto &blk : blocks) {
                const uint64_t bucketed = BucketHeapSize(blk.heapClass, blk.highWater, blk.maxAlignment);
                // Extract minimal covering aliasing dependencies for this block.
                std::vector<PlacedEntry> chrono = blk.placed;
                std::sort(chrono.begin(), chrono.end(), [](const PlacedEntry &a, const PlacedEntry &b) {
                    if (a.firstPass != b.firstPass)
                        return a.firstPass < b.firstPass;
                    if (a.lastPass != b.lastPass)
                        return a.lastPass < b.lastPass;
                    return a.offset < b.offset;
                });

                std::vector<HeapAliasDependency> blockDeps;
                uint32_t                         blockAliased = 0;
                for (size_t i = 0; i < chrono.size(); ++i) {
                    const auto               &cur = chrono[i];
                    std::vector<ByteInterval> uncovered{{cur.offset, cur.end}};
                    std::vector<size_t>       preds;
                    for (size_t j = 0; j < i; ++j) {
                        const auto &prev = chrono[j];
                        if (prev.lastPass < cur.firstPass && prev.offset < cur.end && cur.offset < prev.end)
                            preds.push_back(j);
                    }
                    // Scan predecessors in descending lastPass so newer writes shadow older writes over the same bytes.
                    std::sort(preds.begin(), preds.end(), [&](size_t a, size_t b) {
                        if (chrono[a].lastPass != chrono[b].lastPass)
                            return chrono[a].lastPass > chrono[b].lastPass;
                        return chrono[a].offset < chrono[b].offset;
                    });
                    bool hasAliasPred = false;
                    for (const size_t pIdx : preds) {
                        if (uncovered.empty())
                            break;
                        const auto &prev = chrono[pIdx];
                        if (!IntersectsAny(uncovered, prev.offset, prev.end))
                            continue;
                        hasAliasPred = true;
                        blockDeps.push_back({0, items[prev.itemIndex].isImage, items[prev.itemIndex].resourceIndex,
                                             items[cur.itemIndex].isImage, items[cur.itemIndex].resourceIndex});
                        SubtractInterval(uncovered, prev.offset, prev.end);
                    }
                    if (hasAliasPred)
                        ++blockAliased;
                }

                if (options.requireAliasing && (blockAliased == 0 || bucketed >= blk.sumItemBytes))
                    continue;

                const uint32_t heapIndex = static_cast<uint32_t>(plan.heaps.size());
                const uint64_t heapAlign =
                    blk.heapClass == TransientHeapClass::TEXTURE_MSAA ? std::max<uint64_t>(blk.maxAlignment, 4 * kMiB)
                                                                      : std::max<uint64_t>(blk.maxAlignment, 64 * kKiB);
                plan.heaps.push_back({blk.heapClass, blk.memoryTypeBits, bucketed, blk.highWater, heapAlign});
                plan.totalLogicalBytes += blk.sumItemBytes;
                plan.totalPhysicalBytes += bucketed;
                plan.aliasedItems += blockAliased;

                for (const auto &entry : blk.placed) {
                    const auto &item = items[entry.itemIndex];
                    plan.placements.push_back({item.resourceIndex, item.isImage, heapIndex, entry.offset, item.size});
                }
                for (auto &dep : blockDeps) {
                    dep.heapIndex = heapIndex;
                    plan.dependencies.push_back(dep);
                }
            }
        }

        return plan;
    }
} // namespace sky::aurora
