//
// Created on 2026/10/16.
//

#include <common/FrameTransientPool.h>

#include <algorithm>
#include <aurora/rhi/Device.h>
#include <limits>
#include <unordered_set>

namespace sky::aurora {
    namespace {
        template <typename Resource, typename Compatible>
        std::vector<uint32_t> AssignBacking(std::vector<uint32_t>                    used,
                                            std::span<const FrameResourceLifetime>   lifetimes,
                                            const std::vector<Resource>             &resources,
                                            Compatible                               compatible)
        {
            std::stable_sort(used.begin(), used.end(), [&](uint32_t a, uint32_t b) { return lifetimes[a].first < lifetimes[b].first; });
            std::vector<uint32_t> mapping(lifetimes.size(), UINT32_MAX), last(lifetimes.size()), roots;
            for (auto index : used) {
                mapping[index] = index;
                if (!resources[index].transient)
                    continue;
                const auto found = std::find_if(roots.begin(), roots.end(),
                                                [&](uint32_t root) { return last[root] < lifetimes[index].first && compatible(root, index); });
                const auto root  = found == roots.end() ? index : *found;
                if (root == index)
                    roots.push_back(root);
                mapping[index] = root;
                last[root]     = lifetimes[index].last;
            }
            return mapping;
        }

        bool IsSameBufferStorage(const Buffer::Descriptor &a, const Buffer::Descriptor &b) noexcept
        {
            return a.size == b.size && a.usage == b.usage && a.memory == b.memory;
        }

        std::variant<FrameError, uint64_t> ComputeLogicalImageBytes(const Image::Descriptor &desc, uint64_t maxBytes) noexcept
        {
            uint64_t       bytes   = 0;
            const uint64_t copies  = uint64_t(desc.arrayLayers) * static_cast<uint32_t>(desc.samples);
            const auto    &fmtInfo = GetImageFormatInfo(desc.format);
            const uint32_t bw      = std::max(1u, fmtInfo.blockWidth);
            const uint32_t bh      = std::max(1u, fmtInfo.blockHeight);
            const uint32_t bSize   = fmtInfo.blockSize;
            if (!copies || !bSize)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Transient image has zero logical footprint"};
            for (uint32_t mip = 0; mip < desc.mipLevels; ++mip) {
                const uint64_t w         = std::max(1u, desc.extent.width >> mip);
                const uint64_t h         = std::max(1u, desc.extent.height >> mip);
                const uint64_t d         = std::max(1u, desc.extent.depth >> mip);
                const uint64_t maxBlocks = (maxBytes - bytes) / copies / bSize;
                const uint64_t bx        = (w + bw - 1) / bw;
                const uint64_t by        = (h + bh - 1) / bh;
                if (!bx || !by || bx > maxBlocks || by > maxBlocks / bx || d > maxBlocks / (bx * by))
                    return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Transient image exceeds pool budget"};
                bytes += (bx * by * d) * bSize * copies;
            }
            return bytes;
        }

        bool IsHeapMemoryTypeCompatible(uint32_t blockBits, uint32_t requiredBits) noexcept
        {
            if (requiredBits == 0 && blockBits == 0)
                return true;
            return blockBits != 0 && (requiredBits & blockBits) == blockBits;
        }
    } // namespace

    void FrameResourceBindings::CommitNativeStates() noexcept
    {
        const size_t count = std::min(imageNativeStates.size(), pendingImageNativeStates.size());
        for (size_t i = 0; i < count; ++i)
            if (imageNativeStates[i] && !pendingImageNativeStates[i].empty())
                *imageNativeStates[i] = pendingImageNativeStates[i];
    }

    void FrameResourceBindings::InvalidateNativeStates() noexcept
    {
        for (const auto &state : imageNativeStates)
            if (state)
                state->clear();
    }

    bool FrameTransientPool::SetAliasingMode(TransientAliasingMode mode) noexcept
    {
        if (!IsValidTransientAliasingMode(mode))
            return false;
        std::lock_guard lock(mutex);
        limits.aliasingMode = mode;
        stats.aliasingMode  = mode;
        return true;
    }

    TransientAliasingMode FrameTransientPool::GetAliasingMode() const noexcept
    {
        std::lock_guard lock(mutex);
        return limits.aliasingMode;
    }

    void FrameTransientPool::Reset()
    {
        std::vector<Entry>                      removedEntries;
        std::vector<std::unique_ptr<HeapBlock>> removedHeaps;
        {
            std::lock_guard lock(mutex);
            removedEntries.swap(entries);
            removedHeaps.swap(heapBlocks);
            stats              = {};
            stats.aliasingMode = limits.aliasingMode;
            useTick            = 0;
        }
        removedEntries.clear();
        removedHeaps.clear();
    }

    bool FrameTransientPool::MakeRoom(uint64_t bytes, uint64_t epoch, RetiredResources &retired)
    {
        if (!limits.objects || bytes > limits.bytes)
            return false;
        // Reclaim expired stale-epoch or poisoned entries/blocks first so they never starve active frames.
        for (auto it = entries.begin(); it != entries.end();) {
            const bool poisoned = it->image && it->nativeStates && it->nativeStates->empty();
            if ((it->epoch != epoch || poisoned) && it->borrower.expired()) {
                stats.bytes -= it->bytes;
                retired.entries.push_back(std::move(*it));
                it = entries.erase(it);
                ++stats.evictions;
            } else {
                ++it;
            }
        }
        for (auto it = heapBlocks.begin(); it != heapBlocks.end();) {
            auto      &blk      = **it;
            const bool poisoned = std::any_of(blk.placedImages.begin(), blk.placedImages.end(),
                                              [](const PlacedImageEntry &p) { return !p.nativeStates || p.nativeStates->empty(); });
            if ((blk.epoch != epoch || poisoned) && blk.borrower.expired()) {
                stats.bytes -= blk.bytes;
                stats.heapBytes -= blk.bytes;
                retired.heapBlocks.push_back(std::move(*it));
                it = heapBlocks.erase(it);
                ++stats.evictions;
                ++stats.heapEvictions;
            } else {
                ++it;
            }
        }

        while (entries.size() + heapBlocks.size() >= limits.objects || bytes > limits.bytes - stats.bytes) {
            auto     entryVictim = entries.end();
            auto     blockVictim = heapBlocks.end();
            uint64_t oldestTick  = std::numeric_limits<uint64_t>::max();
            for (auto it = entries.begin(); it != entries.end(); ++it)
                if (it->borrower.expired() && it->lastUsedTick < oldestTick) {
                    oldestTick  = it->lastUsedTick;
                    entryVictim = it;
                    blockVictim = heapBlocks.end();
                }
            for (auto it = heapBlocks.begin(); it != heapBlocks.end(); ++it)
                if ((*it)->borrower.expired() && (*it)->lastUsedTick < oldestTick) {
                    oldestTick  = (*it)->lastUsedTick;
                    blockVictim = it;
                    entryVictim = entries.end();
                }
            if (entryVictim != entries.end()) {
                stats.bytes -= entryVictim->bytes;
                retired.entries.push_back(std::move(*entryVictim));
                entries.erase(entryVictim);
                ++stats.evictions;
            } else if (blockVictim != heapBlocks.end()) {
                stats.bytes -= (*blockVictim)->bytes;
                stats.heapBytes -= (*blockVictim)->bytes;
                retired.heapBlocks.push_back(std::move(*blockVictim));
                heapBlocks.erase(blockVictim);
                ++stats.evictions;
                ++stats.heapEvictions;
            } else {
                return false;
            }
        }
        return true;
    }

    std::variant<FrameError, FrameResourceBindings>
    FrameTransientPool::Acquire(const FrameGraphData             &data,
                                const FrameGraphAnalysis         &analysis,
                                uint64_t                          epoch,
                                const FrameTransientAcquireHints *hints)
    {
        if (!epoch)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        FrameResourceBindings bindings;
        bindings.payload = data.payload;
        std::unordered_set<const RefObject *> retainedObjects;
        auto                                  retainObject = [&](RefObject *object) {
            if (object && retainedObjects.insert(object).second)
                bindings.objects.emplace_back(object);
        };
        auto retainShader = [&](const ShaderPtr &shader, const FrameBindingGroups &groups) {
            retainObject(shader.Get());
            for (const auto &use : groups)
                if (use.group)
                    for (const auto &sampler : use.group->GetData().samplers)
                        retainObject(sampler.sampler.Get());
        };
        for (auto index : analysis.livePasses) {
            if (const auto *raster = std::get_if<FrameRasterPass>(&data.passes[index]))
                for (const auto &draw : raster->draws)
                    retainShader(draw.shader, draw.groups);
            if (const auto *compute = std::get_if<FrameComputePass>(&data.passes[index]))
                retainShader(compute->shader, compute->groups);
        }

        bindings.buffers.resize(data.buffers.size());
        bindings.images.resize(data.images.size());
        bindings.imageNativeStates.resize(data.images.size());
        bindings.pendingImageNativeStates.resize(data.images.size());
        bindings.bufferHeapIndex.assign(data.buffers.size(), UINT32_MAX);
        bindings.imageHeapIndex.assign(data.images.size(), UINT32_MAX);
        bindings.bufferHeapAliased.assign(data.buffers.size(), 0);
        bindings.imageHeapAliased.assign(data.images.size(), 0);
        bindings.memorylessImages.assign(data.images.size(), 0);
        bindings.effectiveImageDescriptors.resize(data.images.size());

        const auto bufLifetimes = (hints && hints->bufferLifetimes.size() == data.buffers.size())
                                      ? hints->bufferLifetimes
                                      : std::span<const FrameResourceLifetime>(analysis.bufferLifetimes);
        const auto imgLifetimes = (hints && hints->imageLifetimes.size() == data.images.size())
                                      ? hints->imageLifetimes
                                      : std::span<const FrameResourceLifetime>(analysis.imageLifetimes);
        const auto isMemoryless = [&](uint32_t i) {
            return data.images[i].transient && hints && i < hints->memorylessImages.size() && hints->memorylessImages[i] != 0;
        };
        const auto isTransientInput = [&](uint32_t i) {
            return data.images[i].transient && hints && i < hints->transientInputAttachmentImages.size() &&
                   hints->transientInputAttachmentImages[i] != 0;
        };
        for (uint32_t i = 0; i < data.images.size(); ++i) {
            auto desc = data.images[i].descriptor;
            if (data.images[i].transient) {
                if (isTransientInput(i))
                    desc.usage |= ImageUsageFlagBit::INPUT_ATTACHMENT;
                if (isMemoryless(i)) {
                    bindings.memorylessImages[i] = 1u;
                    ImageUsageFlags kept         = ImageUsageFlagBit::TRANSIENT;
                    if (desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                        kept |= ImageUsageFlagBit::RENDER_TARGET;
                    if (desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
                        kept |= ImageUsageFlagBit::DEPTH_STENCIL;
                    if (desc.usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT))
                        kept |= ImageUsageFlagBit::INPUT_ATTACHMENT;
                    desc.usage = kept;
                }
            }
            bindings.effectiveImageDescriptors[i] = desc;
        }

        // Layer 1: Same-descriptor object-level reuse for non-overlapping transients.
        bindings.bufferBacking = AssignBacking(analysis.usedBuffers, bufLifetimes, data.buffers, [&](uint32_t a, uint32_t b) {
            const auto &x = data.buffers[a].transient;
            const auto &y = data.buffers[b].transient;
            return x && y && IsSameBufferStorage(*x, *y);
        });
        bindings.imageBacking = AssignBacking(analysis.usedImages, imgLifetimes, data.images, [&](uint32_t a, uint32_t b) {
            return data.images[a].transient && data.images[b].transient &&
                   IsSameImageStorage(bindings.effectiveImageDescriptors[a], bindings.effectiveImageDescriptors[b]);
        });

        // Compute union lifetime hulls for every Layer 1 physical root so Layer 2 never overlaps aliased same-descriptor uses.
        std::vector<FrameResourceLifetime> bufferRootLifetimes(data.buffers.size());
        std::vector<FrameResourceLifetime> imageRootLifetimes(data.images.size());
        for (auto index : analysis.usedBuffers) {
            const uint32_t root = bindings.bufferBacking[index];
            const auto    &lt   = bufLifetimes[index];
            bufferRootLifetimes[root].first = std::min(bufferRootLifetimes[root].first, lt.first);
            bufferRootLifetimes[root].last  = std::max(bufferRootLifetimes[root].last, lt.last);
        }
        for (auto index : analysis.usedImages) {
            const uint32_t root = bindings.imageBacking[index];
            const auto    &lt   = imgLifetimes[index];
            imageRootLifetimes[root].first = std::min(imageRootLifetimes[root].first, lt.first);
            imageRootLifetimes[root].last  = std::max(imageRootLifetimes[root].last, lt.last);
        }

        // Compute logical bytes per transient root upfront and collect Layer 2 candidates if HEAP mode is active.
        std::vector<uint64_t> logicalImageBytes(data.images.size(), 0);
        uint64_t              totalLogicalBytes = 0;
        for (auto index : analysis.usedBuffers) {
            const auto &input = data.buffers[index];
            if (input.transient)
                totalLogicalBytes += input.transient->size;
        }
        for (auto index : analysis.usedImages) {
            const auto &input = data.images[index];
            if (!input.transient)
                continue;
            const auto bytes = ComputeLogicalImageBytes(input.descriptor, std::numeric_limits<uint64_t>::max());
            if (const auto *error = std::get_if<FrameError>(&bytes))
                return *error;
            const uint64_t val       = std::get<uint64_t>(bytes);
            logicalImageBytes[index] = val;
            totalLogicalBytes += val;
        }

        TransientAliasingMode requestedMode = TransientAliasingMode::OBJECT;
        {
            std::lock_guard lock(mutex);
            requestedMode = limits.aliasingMode;
        }
        const bool useHeapAliasing =
            requestedMode == TransientAliasingMode::HEAP && device.GetCapability().supportsTransientHeapAliasing;
        bindings.aliasingMode = useHeapAliasing ? TransientAliasingMode::HEAP : TransientAliasingMode::OBJECT;

        TransientHeapPlan heapPlan;
        if (useHeapAliasing) {
            std::vector<TransientAllocationItem> items;
            for (auto index : analysis.usedBuffers) {
                if (bindings.bufferBacking[index] != index || !data.buffers[index].transient)
                    continue;
                const auto req = device.GetTransientBufferMemoryRequirements(*data.buffers[index].transient);
                if (!req.valid || !req.size)
                    continue;
                const auto &lt = bufferRootLifetimes[index];
                items.push_back({index, false, TransientHeapClass::BUFFER, req.memoryTypeBits, req.size, std::max<uint64_t>(1, req.alignment),
                                 lt.first, lt.last});
            }
            for (auto index : analysis.usedImages) {
                if (bindings.imageBacking[index] != index || !data.images[index].transient || bindings.memorylessImages[index])
                    continue;
                const auto &desc = bindings.effectiveImageDescriptors[index];
                const auto  req  = device.GetTransientImageMemoryRequirements(desc);
                if (!req.valid || !req.size)
                    continue;
                const auto &lt = imageRootLifetimes[index];
                items.push_back({index, true, ClassifyTransientImageHeap(desc), req.memoryTypeBits, req.size, std::max<uint64_t>(1, req.alignment),
                                 lt.first, lt.last});
            }
            if (items.size() >= 2) {
                TransientHeapPlanOptions planOpts;
                planOpts.maxBlockBytes   = std::min<uint64_t>(64ull * 1024 * 1024, limits.bytes);
                planOpts.requireAliasing = true;
                heapPlan                 = PlanTransientHeaps(items, planOpts);
            }
        }

        // Destroy evicted GPU resources after releasing mutex.
        RetiredResources retired;
        std::lock_guard  lock(mutex);
        const uint64_t   tick   = ++useTick;
        auto             borrow = [&](std::weak_ptr<const void> &borrower, uint64_t &lastUsedTick) {
            if (!bindings.transientLease)
                bindings.transientLease = std::make_shared<const uint8_t>(0);
            borrower     = bindings.transientLease;
            lastUsedTick = tick;
        };

        uint64_t physicalFrameBytes = 0;

        // Layer 2: Acquire or allocate pooled TransientHeapBlocks and place aliased resources.
        if (!heapPlan.heaps.empty()) {
            std::vector<HeapBlock *> resolvedBlocks(heapPlan.heaps.size(), nullptr);
            bool                     heapFailed = false;

            for (size_t h = 0; h < heapPlan.heaps.size(); ++h) {
                const auto &spec = heapPlan.heaps[h];
                HeapBlock  *best = nullptr;
                for (const auto &blkPtr : heapBlocks) {
                    auto &blk = *blkPtr;
                    if (blk.epoch != epoch || !blk.borrower.expired() || blk.heapClass != spec.heapClass || blk.alignment < spec.alignment ||
                        blk.bytes < spec.size || blk.bytes > spec.size * 2)
                        continue;
                    if (!IsHeapMemoryTypeCompatible(blk.memoryTypeBits, spec.memoryTypeBits))
                        continue;
                    if (!best || blk.bytes < best->bytes)
                        best = &blk;
                }
                if (best) {
                    borrow(best->borrower, best->lastUsedTick);
                    resolvedBlocks[h] = best;
                    ++stats.heapReuses;
                    physicalFrameBytes += best->bytes;
                    continue;
                }
                if (!MakeRoom(spec.size, epoch, retired)) {
                    heapFailed = true;
                    break;
                }
                TransientMemoryHeapPtr heap(device.CreateTransientHeap(spec.heapClass, spec.size, spec.alignment, spec.memoryTypeBits));
                if (!heap) {
                    heapFailed = true;
                    break;
                }
                auto blk            = std::make_unique<HeapBlock>();
                blk->heapClass      = spec.heapClass;
                blk->memoryTypeBits = heap->GetMemoryTypeBits();
                blk->bytes          = heap->GetSize();
                blk->alignment      = heap->GetAlignment();
                blk->epoch          = epoch;
                blk->heap           = std::move(heap);
                borrow(blk->borrower, blk->lastUsedTick);
                stats.bytes += blk->bytes;
                stats.heapBytes += blk->bytes;
                ++stats.heapAllocations;
                physicalFrameBytes += blk->bytes;
                resolvedBlocks[h] = blk.get();
                heapBlocks.push_back(std::move(blk));
            }

            if (!heapFailed) {
                std::vector<uint8_t>  blockHasMultiple(heapPlan.heaps.size(), 0);
                std::vector<uint32_t> blockItemCounts(heapPlan.heaps.size(), 0);
                for (const auto &p : heapPlan.placements)
                    if (++blockItemCounts[p.heapIndex] > 1)
                        blockHasMultiple[p.heapIndex] = 1;

                for (const auto &placement : heapPlan.placements) {
                    auto &blk = *resolvedBlocks[placement.heapIndex];
                    if (placement.isImage) {
                        const uint32_t index = placement.resourceIndex;
                        auto           desc  = bindings.effectiveImageDescriptors[index];
                        auto           found = std::find_if(blk.placedImages.begin(), blk.placedImages.end(), [&](const PlacedImageEntry &entry) {
                            return entry.offset == placement.offset && entry.lastUsedTick != tick && entry.nativeStates &&
                                   !entry.nativeStates->empty() && IsSameImageStorage(entry.descriptor, desc);
                        });
                        if (found != blk.placedImages.end()) {
                            found->lastUsedTick               = tick;
                            bindings.images[index]            = found->image;
                            bindings.imageNativeStates[index] = found->nativeStates;
                            ++stats.reuses;
                        } else {
                            // Evict oldest unused placed image if this block's cache reached capacity.
                            if (blk.placedImages.size() >= HeapBlock::MAX_CACHED_PLACED) {
                                auto victim = blk.placedImages.end();
                                for (auto it = blk.placedImages.begin(); it != blk.placedImages.end(); ++it)
                                    if (it->lastUsedTick != tick && (victim == blk.placedImages.end() || it->lastUsedTick < victim->lastUsedTick))
                                        victim = it;
                                if (victim != blk.placedImages.end()) {
                                    retired.images.push_back(std::move(victim->image));
                                    blk.placedImages.erase(victim);
                                }
                            }
                            ImagePtr placed(device.CreateAliasingImage(*blk.heap, placement.offset, desc));
                            if (!placed)
                                return FrameError{FrameErrorCode::COMPILE_FAILED, "Transient aliased image placement failed"};
                            PlacedImageEntry entry;
                            entry.offset     = placement.offset;
                            entry.descriptor = desc;
#if SKY_ENABLE_RESOURCE_NAME
                            entry.descriptor.name = nullptr;
#endif
                            entry.image                       = placed;
                            entry.nativeStates                = std::make_shared<std::vector<uint32_t>>(uint64_t(desc.mipLevels) * desc.arrayLayers, 0u);
                            entry.lastUsedTick                = tick;
                            bindings.images[index]            = entry.image;
                            bindings.imageNativeStates[index] = entry.nativeStates;
                            blk.placedImages.push_back(std::move(entry));
                            ++stats.allocations;
                        }
                        bindings.imageHeapIndex[index]   = placement.heapIndex;
                        bindings.imageHeapAliased[index] = blockHasMultiple[placement.heapIndex];
                    } else {
                        const uint32_t index = placement.resourceIndex;
                        auto           desc  = *data.buffers[index].transient;
                        auto           found = std::find_if(blk.placedBuffers.begin(), blk.placedBuffers.end(), [&](const PlacedBufferEntry &entry) {
                            return entry.offset == placement.offset && entry.lastUsedTick != tick && IsSameBufferStorage(entry.descriptor, desc);
                        });
                        if (found != blk.placedBuffers.end()) {
                            found->lastUsedTick     = tick;
                            bindings.buffers[index] = found->buffer;
                            ++stats.reuses;
                        } else {
                            if (blk.placedBuffers.size() >= HeapBlock::MAX_CACHED_PLACED) {
                                auto victim = blk.placedBuffers.end();
                                for (auto it = blk.placedBuffers.begin(); it != blk.placedBuffers.end(); ++it)
                                    if (it->lastUsedTick != tick && (victim == blk.placedBuffers.end() || it->lastUsedTick < victim->lastUsedTick))
                                        victim = it;
                                if (victim != blk.placedBuffers.end()) {
                                    retired.buffers.push_back(std::move(victim->buffer));
                                    blk.placedBuffers.erase(victim);
                                }
                            }
                            BufferPtr placed(device.CreateAliasingBuffer(*blk.heap, placement.offset, desc));
                            if (!placed)
                                return FrameError{FrameErrorCode::COMPILE_FAILED, "Transient aliased buffer placement failed"};
                            PlacedBufferEntry entry;
                            entry.offset     = placement.offset;
                            entry.descriptor = desc;
#if SKY_ENABLE_RESOURCE_NAME
                            entry.descriptor.name = nullptr;
#endif
                            entry.buffer            = placed;
                            entry.lastUsedTick      = tick;
                            bindings.buffers[index] = entry.buffer;
                            blk.placedBuffers.push_back(std::move(entry));
                            ++stats.allocations;
                        }
                        bindings.bufferHeapIndex[index]   = placement.heapIndex;
                        bindings.bufferHeapAliased[index] = blockHasMultiple[placement.heapIndex];
                    }
                }
                bindings.heapAliasDependencies = std::move(heapPlan.dependencies);
                bindings.transientHeapBlocks   = static_cast<uint32_t>(heapPlan.heaps.size());
                bindings.transientHeapAliases  = heapPlan.aliasedItems;
                stats.heapAliases += heapPlan.aliasedItems;
            } else {
                // Roll back any borrowed heap blocks from this failed attempt so standalone fallback can proceed cleanly.
                for (auto *blk : resolvedBlocks)
                    if (blk)
                        blk->borrower.reset();
                physicalFrameBytes = 0;
            }
        }

        // Layer 1 / Standalone entries for any root not placed on a shared TransientHeapBlock.
        for (auto index : analysis.usedBuffers) {
            if (bindings.bufferBacking[index] != index)
                continue;
            const auto &input = data.buffers[index];
            if (!input.transient) {
                bindings.buffers[index] = input.buffer;
                continue;
            }
            if (bindings.buffers[index])
                continue;
            auto       desc  = *input.transient;
            const auto found = std::find_if(entries.begin(), entries.end(), [&](const Entry &entry) {
                return entry.buffer && entry.epoch == epoch && entry.borrower.expired() && IsSameBufferStorage(entry.bufferDescriptor, desc);
            });
            if (found != entries.end()) {
                borrow(found->borrower, found->lastUsedTick);
                bindings.buffers[index] = found->buffer;
                physicalFrameBytes += found->bytes;
                ++stats.reuses;
                continue;
            }
            if (!MakeRoom(desc.size, epoch, retired))
                return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Transient pool budget exhausted"};
            Entry entry;
            entry.buffer = BufferPtr(device.CreateBuffer(desc));
            if (!entry.buffer)
                return FrameError{FrameErrorCode::COMPILE_FAILED, "Transient buffer allocation failed"};
            entry.bufferDescriptor = desc;
#if SKY_ENABLE_RESOURCE_NAME
            entry.bufferDescriptor.name = nullptr;
#endif
            entry.bytes = desc.size;
            entry.epoch = epoch;
            borrow(entry.borrower, entry.lastUsedTick);
            bindings.buffers[index] = entry.buffer;
            stats.bytes += entry.bytes;
            physicalFrameBytes += entry.bytes;
            ++stats.allocations;
            entries.push_back(std::move(entry));
        }
        for (auto index : analysis.usedImages) {
            if (bindings.imageBacking[index] != index)
                continue;
            const auto &input = data.images[index];
            if (!input.transient) {
                bindings.images[index] = input.image;
                continue;
            }
            if (bindings.images[index])
                continue;
            auto       desc  = bindings.effectiveImageDescriptors[index];
            const auto found = std::find_if(entries.begin(), entries.end(), [&](const Entry &entry) {
                return entry.image && entry.epoch == epoch && entry.borrower.expired() && entry.nativeStates && !entry.nativeStates->empty() &&
                       IsSameImageStorage(entry.imageDescriptor, desc);
            });
            if (found != entries.end()) {
                borrow(found->borrower, found->lastUsedTick);
                bindings.images[index]            = found->image;
                bindings.imageNativeStates[index] = found->nativeStates;
                physicalFrameBytes += found->bytes;
                ++stats.reuses;
                continue;
            }
            // Memoryless images occupy on-chip tile memory only (0 physical DRAM bytes).
            const uint64_t bytes = bindings.memorylessImages[index] ? 0ull : logicalImageBytes[index];
            if (bytes > limits.bytes || !MakeRoom(bytes, epoch, retired))
                return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Transient pool budget exhausted"};
            Entry entry;
            entry.image = ImagePtr(device.CreateImage(desc));
            if (!entry.image)
                return FrameError{FrameErrorCode::COMPILE_FAILED, "Transient image allocation failed"};
            entry.imageDescriptor = desc;
#if SKY_ENABLE_RESOURCE_NAME
            entry.imageDescriptor.name = nullptr;
#endif
            entry.bytes        = bytes;
            entry.epoch        = epoch;
            entry.nativeStates = std::make_shared<std::vector<uint32_t>>(uint64_t(desc.mipLevels) * desc.arrayLayers, 0u);
            borrow(entry.borrower, entry.lastUsedTick);
            bindings.images[index]            = entry.image;
            bindings.imageNativeStates[index] = entry.nativeStates;
            stats.bytes += bytes;
            physicalFrameBytes += bytes;
            ++stats.allocations;
            entries.push_back(std::move(entry));
        }

        uint32_t objectAliases = 0;
        for (auto index : analysis.usedBuffers)
            if (bindings.bufferBacking[index] != index) {
                const uint32_t root         = bindings.bufferBacking[index];
                bindings.buffers[index]     = bindings.buffers[root];
                bindings.bufferHeapIndex[index]   = bindings.bufferHeapIndex[root];
                bindings.bufferHeapAliased[index] = bindings.bufferHeapAliased[root];
                ++stats.aliases;
                ++objectAliases;
            }
        for (auto index : analysis.usedImages)
            if (bindings.imageBacking[index] != index) {
                const uint32_t root              = bindings.imageBacking[index];
                bindings.images[index]           = bindings.images[root];
                bindings.imageHeapIndex[index]   = bindings.imageHeapIndex[root];
                bindings.imageHeapAliased[index] = bindings.imageHeapAliased[root];
                ++stats.aliases;
                ++objectAliases;
            }

        bindings.transientLogicalBytes  = totalLogicalBytes;
        bindings.transientPhysicalBytes = physicalFrameBytes;
        bindings.transientObjectAliases = objectAliases;
        stats.logicalFrameBytes         = totalLogicalBytes;
        stats.physicalFrameBytes        = physicalFrameBytes;
        return bindings;
    }

    FrameTransientPoolStats FrameTransientPool::GetStats() const
    {
        std::lock_guard lock(mutex);
        auto            result = stats;
        result.objects         = static_cast<uint32_t>(entries.size());
        result.borrowed =
            static_cast<uint32_t>(std::count_if(entries.begin(), entries.end(), [](const Entry &entry) { return !entry.borrower.expired(); }));
        result.heapBlocks = static_cast<uint32_t>(heapBlocks.size());
        result.borrowedHeapBlocks = static_cast<uint32_t>(
            std::count_if(heapBlocks.begin(), heapBlocks.end(), [](const std::unique_ptr<HeapBlock> &blk) { return !blk->borrower.expired(); }));
        return result;
    }
} // namespace sky::aurora
