//
// Created on 2026/10/16.
//

#include <common/FrameTransientPool.h>

#include <algorithm>
#include <aurora/rhi/Device.h>
#include <unordered_set>

namespace sky::aurora {
    namespace {
        template <typename Resource, typename Compatible>
        std::vector<uint32_t> AssignBacking(std::vector<uint32_t>                     used,
                                            const std::vector<FrameResourceLifetime> &lifetimes,
                                            const std::vector<Resource>              &resources,
                                            Compatible                                compatible)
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

    bool FrameTransientPool::MakeRoom(uint64_t bytes, uint64_t epoch)
    {
        if (!limits.objects || bytes > limits.bytes)
            return false;
        // Reclaim expired stale-epoch or indeterminate-state entries first so they never starve or poison active frames.
        for (auto it = entries.begin(); it != entries.end();) {
            const bool poisoned = it->image && it->nativeStates && it->nativeStates->empty();
            if ((it->epoch != epoch || poisoned) && it->borrower.expired()) {
                stats.bytes -= it->bytes;
                it = entries.erase(it);
                ++stats.evictions;
            } else {
                ++it;
            }
        }
        while (entries.size() >= limits.objects || bytes > limits.bytes - stats.bytes) {
            auto victim = entries.end();
            for (auto it = entries.begin(); it != entries.end(); ++it)
                if (it->borrower.expired() && (victim == entries.end() || it->lastUsedTick < victim->lastUsedTick))
                    victim = it;
            if (victim == entries.end())
                return false;
            stats.bytes -= victim->bytes;
            entries.erase(victim);
            ++stats.evictions;
        }
        return true;
    }
    std::variant<FrameError, FrameResourceBindings>
    FrameTransientPool::Acquire(const FrameGraphData &data, const FrameGraphAnalysis &analysis, uint64_t epoch)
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
        bindings.bufferBacking = AssignBacking(analysis.usedBuffers, analysis.bufferLifetimes, data.buffers, [&](uint32_t a, uint32_t b) {
            const auto &x = data.buffers[a].transient;
            const auto &y = data.buffers[b].transient;
            return x && y && x->size == y->size && x->usage == y->usage && x->memory == y->memory;
        });
        bindings.imageBacking  = AssignBacking(analysis.usedImages, analysis.imageLifetimes, data.images, [&](uint32_t a, uint32_t b) {
            return data.images[a].transient && data.images[b].transient && IsSameImageStorage(data.images[a].descriptor, data.images[b].descriptor);
        });
        std::lock_guard lock(mutex);
        const uint64_t  tick   = ++useTick;
        auto            borrow = [&](Entry &entry) {
            if (!bindings.transientLease)
                bindings.transientLease = std::make_shared<const uint8_t>(0);
            entry.borrower     = bindings.transientLease;
            entry.lastUsedTick = tick;
        };
        for (auto index : analysis.usedBuffers) {
            if (bindings.bufferBacking[index] != index)
                continue;
            const auto &input = data.buffers[index];
            if (!input.transient) {
                bindings.buffers[index] = input.buffer;
                continue;
            }
            auto desc = *input.transient;
            const auto found = std::find_if(entries.begin(), entries.end(), [&](const Entry &entry) {
                return entry.buffer && entry.epoch == epoch && entry.borrower.expired() && entry.bufferDescriptor.size == desc.size &&
                       entry.bufferDescriptor.usage == desc.usage && entry.bufferDescriptor.memory == desc.memory;
            });
            if (found != entries.end()) {
                borrow(*found);
                bindings.buffers[index] = found->buffer;
                ++stats.reuses;
                continue;
            }
            if (!MakeRoom(desc.size, epoch))
                return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Transient pool budget exhausted"};
            Entry entry;
            entry.buffer = BufferPtr(device.CreateBuffer(desc));
            if (!entry.buffer)
                return FrameError{FrameErrorCode::COMPILE_FAILED, "Transient buffer allocation failed"};
            entry.bufferDescriptor = desc;
#if SKY_ENABLE_RESOURCE_NAME
            entry.bufferDescriptor.name = nullptr;
#endif
            entry.bytes            = desc.size;
            entry.epoch            = epoch;
            borrow(entry);
            bindings.buffers[index] = entry.buffer;
            stats.bytes += entry.bytes;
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
            auto desc = input.descriptor;
            const auto found = std::find_if(entries.begin(), entries.end(), [&](const Entry &entry) {
                return entry.image && entry.epoch == epoch && entry.borrower.expired() && entry.nativeStates && !entry.nativeStates->empty() &&
                       IsSameImageStorage(entry.imageDescriptor, desc);
            });
            if (found != entries.end()) {
                borrow(*found);
                bindings.images[index]            = found->image;
                bindings.imageNativeStates[index] = found->nativeStates;
                ++stats.reuses;
                continue;
            }
            // Logical texel bytes bound this cache; native allocation padding is backend-dependent.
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
                const uint64_t maxBlocks = (limits.bytes - bytes) / copies / bSize;
                const uint64_t bx        = (w + bw - 1) / bw;
                const uint64_t by        = (h + bh - 1) / bh;
                if (!bx || !by || bx > maxBlocks || by > maxBlocks / bx || d > maxBlocks / (bx * by))
                    return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Transient image exceeds pool budget"};
                bytes += (bx * by * d) * bSize * copies;
            }
            if (!MakeRoom(bytes, epoch))
                return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Transient pool budget exhausted"};
            Entry entry;
            entry.image = ImagePtr(device.CreateImage(desc));
            if (!entry.image)
                return FrameError{FrameErrorCode::COMPILE_FAILED, "Transient image allocation failed"};
            entry.imageDescriptor = desc;
#if SKY_ENABLE_RESOURCE_NAME
            entry.imageDescriptor.name = nullptr;
#endif
            entry.bytes           = bytes;
            entry.epoch           = epoch;
            entry.nativeStates    = std::make_shared<std::vector<uint32_t>>(uint64_t(desc.mipLevels) * desc.arrayLayers, 0u);
            borrow(entry);
            bindings.images[index]            = entry.image;
            bindings.imageNativeStates[index] = entry.nativeStates;
            stats.bytes += bytes;
            ++stats.allocations;
            entries.push_back(std::move(entry));
        }
        for (auto index : analysis.usedBuffers)
            if (bindings.bufferBacking[index] != index) {
                bindings.buffers[index] = bindings.buffers[bindings.bufferBacking[index]];
                ++stats.aliases;
            }
        for (auto index : analysis.usedImages)
            if (bindings.imageBacking[index] != index) {
                bindings.images[index] = bindings.images[bindings.imageBacking[index]];
                ++stats.aliases;
            }
        return bindings;
    }
    FrameTransientPoolStats FrameTransientPool::GetStats() const
    {
        std::lock_guard lock(mutex);
        auto            result = stats;
        result.objects         = static_cast<uint32_t>(entries.size());
        result.borrowed =
            static_cast<uint32_t>(std::count_if(entries.begin(), entries.end(), [](const Entry &entry) { return !entry.borrower.expired(); }));
        return result;
    }
} // namespace sky::aurora
