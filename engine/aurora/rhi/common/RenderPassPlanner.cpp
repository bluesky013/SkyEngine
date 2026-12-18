#include <common/RenderPassPlanner.h>

#include <algorithm>
#include <aurora/rdg/FrameBindings.h>
#include <limits>
#include <unordered_set>

namespace sky::aurora {
    namespace {
        bool RangesOverlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1) noexcept
        {
            return a0 < b1 && b0 < a1;
        }

        bool SubrangesOverlap(const ImageSubRange &a, const ImageSubRange &b) noexcept
        {
            const bool mipOverlap = a.baseLevel < b.baseLevel + b.levels && b.baseLevel < a.baseLevel + a.levels;
            const bool lyrOverlap = a.baseLayer < b.baseLayer + b.layers && b.baseLayer < a.baseLayer + a.layers;
            return mipOverlap && lyrOverlap;
        }

        bool PassHasSideEffect(const FrameGraphPass &pass) noexcept
        {
            return std::visit([](const auto &p) { return p.sideEffect; }, pass);
        }

        bool PassesHaveHazard(const FramePassResourceUses &a, const FramePassResourceUses &b) noexcept
        {
            for (const auto &bu : a.buffers) {
                for (const auto &bv : b.buffers) {
                    if (bu.range.buffer != bv.range.buffer)
                        continue;
                    if (bu.access == FrameAccessMode::READ && bv.access == FrameAccessMode::READ)
                        continue;
                    if (RangesOverlap(bu.range.offset, bu.range.offset + bu.range.size, bv.range.offset, bv.range.offset + bv.range.size))
                        return true;
                }
            }
            for (const auto &iu : a.images) {
                for (const auto &iv : b.images) {
                    if (iu.image != iv.image)
                        continue;
                    if (iu.access == FrameAccessMode::READ && iv.access == FrameAccessMode::READ)
                        continue;
                    if (SubrangesOverlap(iu.range, iv.range))
                        return true;
                }
            }
            return false;
        }

        uint32_t AttachmentTileBytes(PixelFormat format, SampleCount samples) noexcept
        {
            return GetImageFormatInfo(format).blockSize * static_cast<uint32_t>(samples);
        }

        uint64_t EstimateImageLogicalBytes(const Image::Descriptor &desc) noexcept
        {
            const auto    &fmt    = GetImageFormatInfo(desc.format);
            const uint32_t bw     = std::max(1u, fmt.blockWidth);
            const uint32_t bh     = std::max(1u, fmt.blockHeight);
            const uint64_t copies = uint64_t(desc.arrayLayers) * static_cast<uint32_t>(desc.samples);
            uint64_t       bytes  = 0;
            for (uint32_t mip = 0; mip < desc.mipLevels; ++mip) {
                const uint64_t w  = std::max(1u, desc.extent.width >> mip);
                const uint64_t h  = std::max(1u, desc.extent.height >> mip);
                const uint64_t d  = std::max(1u, desc.extent.depth >> mip);
                const uint64_t bx = (w + bw - 1) / bw;
                const uint64_t by = (h + bh - 1) / bh;
                bytes += bx * by * d * fmt.blockSize * copies;
            }
            return bytes;
        }

        struct RasterSignature {
            bool                                                     valid = false;
            Extent2D                                                 extent{};
            SampleCount                                              samples = SampleCount::X1;
            ResolvedRasterColors                                     colors{};
            std::array<uint32_t, MAX_COLOR_ATTACHMENTS>              colorSubresources{};
            std::array<uint32_t, MAX_COLOR_ATTACHMENTS>              colorResolveSubresources{};
            bool                                                     hasAnyResolve          = false;
            bool                                                     hasDepth               = false;
            uint32_t                                                 depthSubresource       = 0;
            uint32_t                                                 depthResolveSubresource = 0;
            std::vector<uint32_t>                                    inputSubresources;
            std::vector<uint32_t>                                    sampledImageIndices;
        };

        RasterSignature ExtractRasterSignature(const FrameGraphData &data, const FrameGraphAnalysis &analysis, uint32_t passIndex) noexcept
        {
            RasterSignature sig;
            const auto     *raster = std::get_if<FrameRasterPass>(&data.passes[passIndex]);
            if (!raster)
                return sig;
            const auto resolvedColors = ResolveColorAttachments(*raster);
            if (std::holds_alternative<FrameError>(resolvedColors))
                return sig;
            sig.colors = std::get<ResolvedRasterColors>(resolvedColors);
            bool hasRef = false;
            for (uint32_t i = 0; i < sig.colors.count; ++i) {
                const auto &att  = sig.colors.attachments[i];
                const auto &desc = data.images[att.image.index].descriptor;
                const auto  view = std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(att.view, desc));
                if (!hasRef) {
                    sig.extent  = view.extent;
                    sig.samples = desc.samples;
                    hasRef      = true;
                }
                sig.colorSubresources[i] = view.subresource;
                if (att.resolve) {
                    sig.hasAnyResolve = true;
                    const auto &rDesc = data.images[att.resolve->image.index].descriptor;
                    sig.colorResolveSubresources[i] =
                        std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(att.resolve->view, rDesc)).subresource;
                }
            }
            if (raster->depth) {
                sig.hasDepth     = true;
                const auto &desc = data.images[raster->depth->image.index].descriptor;
                const auto  view = std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(raster->depth->view, desc));
                if (!hasRef) {
                    sig.extent  = view.extent;
                    sig.samples = desc.samples;
                    hasRef      = true;
                }
                sig.depthSubresource = view.subresource;
                if (raster->depth->resolve) {
                    sig.hasAnyResolve = true;
                    const auto &rDesc = data.images[raster->depth->resolve->image.index].descriptor;
                    sig.depthResolveSubresource =
                        std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(raster->depth->resolve->view, rDesc)).subresource;
                }
            }
            sig.inputSubresources.reserve(raster->inputAttachments.size());
            for (const auto &in : raster->inputAttachments) {
                const auto &desc = data.images[in.image.index].descriptor;
                sig.inputSubresources.push_back(
                    std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(in.view, desc)).subresource);
            }
            for (const auto &use : analysis.passResourceUses[passIndex].images) {
                if (use.kind == FrameImageUseKind::SAMPLED || use.kind == FrameImageUseKind::STORAGE)
                    sig.sampledImageIndices.push_back(use.image.index);
            }
            sig.valid = hasRef;
            return sig;
        }

        bool RasterPassesShareTileLocality(const FrameGraphData &data,
                                           const RasterSignature &a,
                                           const FrameRasterPass &pa,
                                           const RasterSignature &b,
                                           const FrameRasterPass &pb) noexcept
        {
            if (!a.valid || !b.valid || a.extent.width != b.extent.width || a.extent.height != b.extent.height || a.samples != b.samples)
                return false;
            // Do not attract B to A if B samples an image written by A (forces DRAM flush anyway).
            for (const uint32_t sampled : b.sampledImageIndices) {
                for (uint32_t i = 0; i < a.colors.count; ++i)
                    if (a.colors.attachments[i].image.index == sampled)
                        return false;
                if (a.hasDepth && !pa.depth->readOnly && pa.depth->image.index == sampled)
                    return false;
            }
            for (const auto &in : pb.inputAttachments) {
                for (uint32_t i = 0; i < a.colors.count; ++i)
                    if (a.colors.attachments[i].image == in.image && a.colors.attachments[i].view == in.view)
                        return true;
                if (a.hasDepth && pa.depth->image == in.image && pa.depth->view == in.view)
                    return true;
            }
            for (uint32_t i = 0; i < b.colors.count; ++i) {
                if (b.colors.attachments[i].load != LoadOp::LOAD)
                    continue;
                for (uint32_t j = 0; j < a.colors.count; ++j)
                    if (a.colors.attachments[j].image == b.colors.attachments[i].image &&
                        a.colors.attachments[j].view == b.colors.attachments[i].view)
                        return true;
            }
            if (a.hasDepth && b.hasDepth && pa.depth->image == pb.depth->image && pa.depth->view == pb.depth->view &&
                pb.depth->load == LoadOp::LOAD)
                return true;
            return false;
        }

        std::vector<uint32_t> SchedulePassesForLocality(const FrameGraphData             &data,
                                                        const FrameGraphAnalysis         &analysis,
                                                        const std::vector<RasterSignature> &sigs,
                                                        const RenderPassMergePolicy      &policy)
        {
            const uint32_t count = static_cast<uint32_t>(analysis.livePasses.size());
            if (!policy.allowPassClustering || !policy.allowSubpassMerge || count <= 2)
                return analysis.livePasses;

            std::vector<std::vector<uint32_t>> adj(count);
            std::vector<uint32_t>              inDegree(count, 0);
            auto                               addEdge = [&](uint32_t u, uint32_t v) {
                if (std::find(adj[u].begin(), adj[u].end(), v) == adj[u].end()) {
                    adj[u].push_back(v);
                    ++inDegree[v];
                }
            };

            // Side-effect passes act as strict ordering barriers; all other edges follow exact RAW/WAR/WAW hazards.
            for (uint32_t u = 0; u < count; ++u) {
                const uint32_t passU = analysis.livePasses[u];
                const bool     seU   = PassHasSideEffect(data.passes[passU]);
                for (uint32_t v = u + 1; v < count; ++v) {
                    const uint32_t passV = analysis.livePasses[v];
                    if (seU || PassHasSideEffect(data.passes[passV]) ||
                        PassesHaveHazard(analysis.passResourceUses[passU], analysis.passResourceUses[passV])) {
                        addEdge(u, v);
                    }
                }
            }

            std::vector<uint32_t> ready;
            ready.reserve(count);
            for (uint32_t i = 0; i < count; ++i)
                if (inDegree[i] == 0)
                    ready.push_back(i);

            std::vector<uint32_t> scheduled;
            scheduled.reserve(count);
            uint32_t prevNode = UINT32_MAX;
            while (!ready.empty()) {
                std::sort(ready.begin(), ready.end());
                size_t pick = 0;
                if (prevNode != UINT32_MAX && sigs[prevNode].valid) {
                    const auto &prevRaster = std::get<FrameRasterPass>(data.passes[analysis.livePasses[prevNode]]);
                    // Prefer an immediate ready raster pass sharing tile locality with the previous raster pass.
                    for (size_t idx = 0; idx < ready.size(); ++idx) {
                        const uint32_t cand = ready[idx];
                        if (!sigs[cand].valid)
                            continue;
                        const auto &candRaster = std::get<FrameRasterPass>(data.passes[analysis.livePasses[cand]]);
                        if (RasterPassesShareTileLocality(data, sigs[prevNode], prevRaster, sigs[cand], candRaster)) {
                            pick = idx;
                            break;
                        }
                    }
                }
                const uint32_t chosen = ready[pick];
                ready.erase(ready.begin() + static_cast<ptrdiff_t>(pick));
                scheduled.push_back(analysis.livePasses[chosen]);
                prevNode = chosen;
                for (const uint32_t next : adj[chosen]) {
                    if (--inDegree[next] == 0)
                        ready.push_back(next);
                }
            }
            return scheduled.size() == count ? scheduled : analysis.livePasses;
        }

        // Attempts to append `raster` as a subpass into `group`. Leaves `group` untouched on failure.
        bool TryAppendSubpass(const FrameGraphData        &data,
                              const FrameGraphAnalysis    &analysis,
                              const FrameRasterPass       &raster,
                              const RasterSignature       &sig,
                              uint32_t                     logicalPass,
                              const RenderPassMergePolicy &policy,
                              PlannedRenderPass           &group)
        {
            const bool isFirst = group.subpasses.empty();
            if (!isFirst) {
                if (!policy.allowSubpassMerge)
                    return false;
                if (sig.extent.width != group.extent.width || sig.extent.height != group.extent.height || sig.samples != group.samples)
                    return false;
                // Previous subpass with resolve closes the group (resolve runs at subpass/encoder tail).
                const auto &prevSub = group.subpasses.back();
                if (prevSub.depthResolveAttachment != UINT32_MAX)
                    return false;
                for (const uint32_t r : prevSub.colorResolveAttachments)
                    if (r != UINT32_MAX)
                        return false;
                if (sig.hasAnyResolve && !policy.allowTailResolveMerge)
                    return false;
                // Sampling/storage-reading an attachment written by an earlier subpass of this group forces a flush.
                for (const uint32_t sampledImg : sig.sampledImageIndices) {
                    for (const auto &att : group.attachments) {
                        if (att.image != GraphImageHandle{} && att.image.index == sampledImg && !att.isReadOnly)
                            return false;
                    }
                }
                // Reject merging if an earlier subpass sampled/storage-read an image this subpass adds as an attachment.
                const auto attachmentMatches = [&](uint32_t imgIndex) {
                    for (uint32_t i = 0; i < sig.colors.count; ++i) {
                        const auto &c = sig.colors.attachments[i];
                        if ((c.image != GraphImageHandle{} && c.image.index == imgIndex) ||
                            (c.resolve && c.resolve->image != GraphImageHandle{} && c.resolve->image.index == imgIndex))
                            return true;
                    }
                    if (sig.hasDepth &&
                        ((raster.depth->image != GraphImageHandle{} && raster.depth->image.index == imgIndex) ||
                         (raster.depth->resolve && raster.depth->resolve->image != GraphImageHandle{} &&
                          raster.depth->resolve->image.index == imgIndex)))
                        return true;
                    return false;
                };
                for (const auto &earlier : group.subpasses) {
                    for (const auto &use : analysis.passResourceUses[earlier.logicalPass].images) {
                        if ((use.kind == FrameImageUseKind::SAMPLED || use.kind == FrameImageUseKind::STORAGE) &&
                            attachmentMatches(use.image.index))
                            return false;
                    }
                }
            }

            // Work on a candidate copy so a rejected merge leaves `group` cleanly unmodified.
            PlannedRenderPass candidate = group;
            if (isFirst) {
                candidate.extent  = sig.extent;
                candidate.samples = sig.samples;
            }

            // Separate union color attachments (0..colorAttachmentCount-1) from non-color attachments.
            std::vector<PlannedAttachment> colorUnion(candidate.attachments.begin(),
                                                      candidate.attachments.begin() + candidate.colorAttachmentCount);
            std::vector<PlannedAttachment> otherUnion(candidate.attachments.begin() + candidate.colorAttachmentCount,
                                                      candidate.attachments.end());

            auto findColor = [&](GraphImageHandle img, uint32_t sub) -> uint32_t {
                for (uint32_t i = 0; i < colorUnion.size(); ++i)
                    if (colorUnion[i].image == img && colorUnion[i].subresource == sub)
                        return i;
                return UINT32_MAX;
            };
            auto findDepth = [&](GraphImageHandle img, uint32_t sub) -> uint32_t {
                for (uint32_t i = 0; i < otherUnion.size(); ++i)
                    if (otherUnion[i].isDepth && !otherUnion[i].isResolve && otherUnion[i].image == img && otherUnion[i].subresource == sub)
                        return i;
                return UINT32_MAX;
            };

            // Verify depth attachment compatibility (at most one depth attachment per merged RenderPass).
            bool     sharesAttachment = false;
            uint32_t existingDepthIdx = UINT32_MAX;
            for (uint32_t i = 0; i < otherUnion.size(); ++i) {
                if (otherUnion[i].isDepth && !otherUnion[i].isResolve) {
                    existingDepthIdx = i;
                    break;
                }
            }
            if (sig.hasDepth) {
                if (existingDepthIdx != UINT32_MAX) {
                    const auto &d = otherUnion[existingDepthIdx];
                    if (d.image != raster.depth->image || d.subresource != sig.depthSubresource)
                        return false;
                    if (raster.depth->load == LoadOp::CLEAR)
                        return false;
                    if (!d.isReadOnly && d.store == StoreOp::DONT_CARE)
                        return false;
                    // Transitioning from readOnly back to writable depth mid-render-pass is disallowed.
                    if (d.isReadOnly && !raster.depth->readOnly)
                        return false;
                    sharesAttachment = true;
                }
            }

            // First place/validate color outputs of this subpass into colorUnion.
            uint32_t maxColorLoc = 0;
            for (uint32_t i = 0; i < sig.colors.count; ++i)
                maxColorLoc = std::max(maxColorLoc, sig.colors.attachments[i].slot + 1);
            if (!policy.allowSparseColorSlots && maxColorLoc != sig.colors.count)
                return false;

            PlannedSubpass sub;
            sub.logicalPass = logicalPass;
            sub.colorAttachments.assign(maxColorLoc, UINT32_MAX);
            sub.colorAttachmentSources.assign(maxColorLoc, UINT32_MAX);
            sub.colorResolveAttachments.assign(maxColorLoc, UINT32_MAX);

            const uint32_t initialColorCount = static_cast<uint32_t>(colorUnion.size());
            if (!policy.allowIndependentOutputRemapping) {
                // Slot-aligned mode (Metal): SV_Target{slot} MUST occupy union color slot `slot`,
                // and color inputAttachments[slot] MUST occupy union color slot `slot`.
                uint32_t requiredSlots = static_cast<uint32_t>(colorUnion.size());
                requiredSlots          = std::max(requiredSlots, maxColorLoc);
                for (const auto &in : raster.inputAttachments)
                    if (data.images[in.image.index].descriptor.format != PixelFormat::D32)
                        requiredSlots = std::max(requiredSlots, in.slot + 1);
                if (requiredSlots > policy.maxColorAttachments)
                    return false;
                colorUnion.resize(requiredSlots);
                for (uint32_t i = 0; i < sig.colors.count; ++i) {
                    const auto    &att     = sig.colors.attachments[i];
                    const uint32_t loc     = att.slot;
                    const uint32_t subRes  = sig.colorSubresources[i];
                    const uint32_t already = findColor(att.image, subRes);
                    if (already != UINT32_MAX && already != loc)
                        return false;
                    if (colorUnion[loc].image != GraphImageHandle{} &&
                        (colorUnion[loc].image != att.image || colorUnion[loc].subresource != subRes))
                        return false;
                    if (colorUnion[loc].image == GraphImageHandle{}) {
                        PlannedAttachment pa;
                        pa.image        = att.image;
                        pa.view         = att.view;
                        pa.subresource  = subRes;
                        pa.load         = att.load;
                        pa.store        = att.store;
                        pa.clear        = att.clear;
                        colorUnion[loc] = pa;
                    } else {
                        if (att.load == LoadOp::CLEAR || colorUnion[loc].store == StoreOp::DONT_CARE)
                            return false;
                        colorUnion[loc].store = att.store;
                        if (loc < initialColorCount)
                            sharesAttachment = true;
                    }
                    sub.colorAttachments[loc]       = loc;
                    sub.colorAttachmentSources[loc] = i;
                }
                for (size_t k = 0; k < raster.inputAttachments.size(); ++k) {
                    const auto    &in     = raster.inputAttachments[k];
                    const uint32_t subRes = sig.inputSubresources[k];
                    const auto    &desc   = data.images[in.image.index].descriptor;
                    if (desc.format == PixelFormat::D32)
                        return false; // Metal [[color(N)]] cannot fetch depth.
                    const uint32_t already = findColor(in.image, subRes);
                    if (already != UINT32_MAX && already != in.slot)
                        return false;
                    if (colorUnion[in.slot].image != GraphImageHandle{} &&
                        (colorUnion[in.slot].image != in.image || colorUnion[in.slot].subresource != subRes))
                        return false;
                    if (colorUnion[in.slot].image == GraphImageHandle{}) {
                        PlannedAttachment pa;
                        pa.image            = in.image;
                        pa.view             = in.view;
                        pa.subresource      = subRes;
                        pa.load             = LoadOp::LOAD;
                        pa.store            = StoreOp::STORE;
                        pa.usedAsInput      = true;
                        colorUnion[in.slot] = pa;
                    } else {
                        if (colorUnion[in.slot].store == StoreOp::DONT_CARE)
                            return false;
                        colorUnion[in.slot].usedAsInput = true;
                        if (in.slot < initialColorCount)
                            sharesAttachment = true;
                    }
                }
                if (!policy.allowSparseColorSlots) {
                    for (const auto &c : colorUnion)
                        if (c.image == GraphImageHandle{})
                            return false;
                }
            } else {
                // Independent remapping mode (Vulkan RenderPass2 / Dynamic Rendering Local Read).
                for (uint32_t i = 0; i < sig.colors.count; ++i) {
                    const auto    &att    = sig.colors.attachments[i];
                    const uint32_t loc    = att.slot;
                    const uint32_t subRes = sig.colorSubresources[i];
                    uint32_t       idx    = findColor(att.image, subRes);
                    if (idx == UINT32_MAX) {
                        if (colorUnion.size() >= policy.maxColorAttachments)
                            return false;
                        PlannedAttachment pa;
                        pa.image       = att.image;
                        pa.view        = att.view;
                        pa.subresource = subRes;
                        pa.load        = att.load;
                        pa.store       = att.store;
                        pa.clear       = att.clear;
                        idx            = static_cast<uint32_t>(colorUnion.size());
                        colorUnion.push_back(pa);
                    } else {
                        if (att.load == LoadOp::CLEAR || colorUnion[idx].store == StoreOp::DONT_CARE)
                            return false;
                        colorUnion[idx].store = att.store;
                        if (idx < initialColorCount)
                            sharesAttachment = true;
                    }
                    sub.colorAttachments[loc]       = idx;
                    sub.colorAttachmentSources[loc] = i;
                }
            }

            // Handle depth attachment in otherUnion.
            uint32_t depthOtherIdx = existingDepthIdx;
            if (sig.hasDepth) {
                if (depthOtherIdx == UINT32_MAX) {
                    PlannedAttachment da;
                    da.image       = raster.depth->image;
                    da.view        = raster.depth->view;
                    da.subresource = sig.depthSubresource;
                    da.isDepth     = true;
                    da.isReadOnly  = raster.depth->readOnly;
                    da.load        = raster.depth->load;
                    da.store       = raster.depth->store;
                    da.depthClear  = raster.depth->clear;
                    depthOtherIdx  = static_cast<uint32_t>(otherUnion.size());
                    otherUnion.push_back(da);
                } else {
                    otherUnion[depthOtherIdx].isReadOnly = otherUnion[depthOtherIdx].isReadOnly && raster.depth->readOnly;
                    if (!raster.depth->readOnly)
                        otherUnion[depthOtherIdx].store = raster.depth->store;
                }
                sub.depthReadOnly = raster.depth->readOnly;
            }

            // Place/validate input attachments (independent-remapping path & slot table building).
            uint32_t maxInputSlot = 0;
            for (const auto &in : raster.inputAttachments)
                maxInputSlot = std::max(maxInputSlot, in.slot + 1);
            sub.inputAttachments.assign(maxInputSlot, UINT32_MAX);
            // Track input attachment references temporarily as (isOther, localIdx) so colorUnion growth preserves offsets.
            struct PendingInput {
                uint32_t slot    = 0;
                bool     isOther = false;
                uint32_t idx     = UINT32_MAX;
            };
            std::vector<PendingInput> pendingInputs;
            pendingInputs.reserve(raster.inputAttachments.size());
            for (size_t k = 0; k < raster.inputAttachments.size(); ++k) {
                const auto    &in     = raster.inputAttachments[k];
                const uint32_t subRes = sig.inputSubresources[k];
                const bool     isDepthImg = data.images[in.image.index].descriptor.format == PixelFormat::D32;
                if (isDepthImg) {
                    if (!policy.allowDepthInputAttachment)
                        return false;
                    uint32_t dIdx = findDepth(in.image, subRes);
                    if (dIdx == UINT32_MAX) {
                        if (existingDepthIdx != UINT32_MAX)
                            return false; // Different depth image than the render pass's depth attachment.
                        PlannedAttachment da;
                        da.image       = in.image;
                        da.view        = in.view;
                        da.subresource = subRes;
                        da.isDepth     = true;
                        da.isReadOnly  = true;
                        da.usedAsInput = true;
                        da.load        = LoadOp::LOAD;
                        da.store       = StoreOp::STORE;
                        dIdx           = static_cast<uint32_t>(otherUnion.size());
                        otherUnion.push_back(da);
                        existingDepthIdx = dIdx;
                    } else {
                        otherUnion[dIdx].usedAsInput = true;
                        if (dIdx == existingDepthIdx && existingDepthIdx != UINT32_MAX)
                            sharesAttachment = true;
                    }
                    pendingInputs.push_back({in.slot, true, dIdx});
                } else {
                    uint32_t cIdx = findColor(in.image, subRes);
                    if (cIdx == UINT32_MAX) {
                        if (!policy.allowIndependentOutputRemapping)
                            return false;
                        if (colorUnion.size() >= policy.maxColorAttachments)
                            return false;
                        PlannedAttachment pa;
                        pa.image       = in.image;
                        pa.view        = in.view;
                        pa.subresource = subRes;
                        pa.usedAsInput = true;
                        pa.load        = LoadOp::LOAD;
                        pa.store       = StoreOp::STORE;
                        cIdx           = static_cast<uint32_t>(colorUnion.size());
                        colorUnion.push_back(pa);
                    } else {
                        if (cIdx < initialColorCount && colorUnion[cIdx].store == StoreOp::DONT_CARE)
                            return false;
                        colorUnion[cIdx].usedAsInput = true;
                        if (cIdx < initialColorCount)
                            sharesAttachment = true;
                    }
                    pendingInputs.push_back({in.slot, false, cIdx});
                }
            }

            // Merging completely disjoint passes wastes tile memory without saving any DRAM traffic.
            if (!isFirst && !sharesAttachment)
                return false;

            // Append tail resolve attachments (color + depth) to otherUnion.
            std::vector<uint32_t> pendingColorResolves(sig.colors.count, UINT32_MAX);
            for (uint32_t i = 0; i < sig.colors.count; ++i) {
                if (!sig.colors.attachments[i].resolve)
                    continue;
                const auto &res = *sig.colors.attachments[i].resolve;
                // Resolve target cannot alias any existing attachment in the group.
                if (findColor(res.image, sig.colorResolveSubresources[i]) != UINT32_MAX)
                    return false;
                PlannedAttachment ra;
                ra.image       = res.image;
                ra.view        = res.view;
                ra.subresource = sig.colorResolveSubresources[i];
                ra.isResolve   = true;
                ra.load        = LoadOp::DONT_CARE;
                ra.store       = StoreOp::STORE;
                pendingColorResolves[i] = static_cast<uint32_t>(otherUnion.size());
                otherUnion.push_back(ra);
            }
            uint32_t pendingDepthResolve = UINT32_MAX;
            if (sig.hasDepth && raster.depth->resolve) {
                const auto &res = *raster.depth->resolve;
                PlannedAttachment ra;
                ra.image            = res.image;
                ra.view             = res.view;
                ra.subresource      = sig.depthResolveSubresource;
                ra.isDepth          = true;
                ra.isResolve        = true;
                ra.load             = LoadOp::DONT_CARE;
                ra.store            = StoreOp::STORE;
                ra.depthResolveMode = res.mode;
                pendingDepthResolve = static_cast<uint32_t>(otherUnion.size());
                otherUnion.push_back(ra);
            }

            const uint32_t newColorCount = static_cast<uint32_t>(colorUnion.size());
            const uint32_t totalCount    = newColorCount + static_cast<uint32_t>(otherUnion.size());
            if (newColorCount > policy.maxColorAttachments || totalCount > policy.maxTotalAttachments)
                return false;

            // Enforce tile color memory budget (bytes/pixel * samples across live union color slots).
            uint32_t tileBytes = 0;
            for (const auto &c : colorUnion)
                if (c.image != GraphImageHandle{})
                    tileBytes += AttachmentTileBytes(data.images[c.image.index].descriptor.format, candidate.samples);
            if (!isFirst && policy.maxTileColorBytesPerPixel > 0 && tileBytes > policy.maxTileColorBytesPerPixel)
                return false;

            // Shift existing subpasses' non-color attachment indices by delta in colorUnion size.
            const uint32_t colorDelta = newColorCount - candidate.colorAttachmentCount;
            if (colorDelta > 0) {
                auto shiftIndex = [&](uint32_t &idx) {
                    if (idx != UINT32_MAX && idx >= candidate.colorAttachmentCount)
                        idx += colorDelta;
                };
                for (auto &prev : candidate.subpasses) {
                    shiftIndex(prev.depthAttachment);
                    shiftIndex(prev.depthResolveAttachment);
                    for (auto &r : prev.colorResolveAttachments)
                        shiftIndex(r);
                    for (auto &in : prev.inputAttachments)
                        shiftIndex(in);
                }
            }

            // Finalize this subpass's indices into the merged attachment vector.
            if (sig.hasDepth && depthOtherIdx != UINT32_MAX)
                sub.depthAttachment = newColorCount + depthOtherIdx;
            if (pendingDepthResolve != UINT32_MAX)
                sub.depthResolveAttachment = newColorCount + pendingDepthResolve;
            for (uint32_t i = 0; i < sig.colors.count; ++i)
                if (pendingColorResolves[i] != UINT32_MAX)
                    sub.colorResolveAttachments[sig.colors.attachments[i].slot] = newColorCount + pendingColorResolves[i];
            for (const auto &pi : pendingInputs) {
                const uint32_t mergedIdx      = pi.isOther ? (newColorCount + pi.idx) : pi.idx;
                sub.inputAttachments[pi.slot] = mergedIdx;
                for (const uint32_t colorIdx : sub.colorAttachments)
                    if (colorIdx != UINT32_MAX && colorIdx == mergedIdx)
                        sub.hasColorLocalRead = true;
            }

            // Rebuild combined attachments vector: colorUnion followed by otherUnion.
            candidate.attachments.clear();
            candidate.attachments.reserve(totalCount);
            candidate.attachments.insert(candidate.attachments.end(), colorUnion.begin(), colorUnion.end());
            candidate.attachments.insert(candidate.attachments.end(), otherUnion.begin(), otherUnion.end());
            candidate.colorAttachmentCount   = newColorCount;
            candidate.tileColorBytesPerPixel = tileBytes;
            candidate.subpasses.push_back(std::move(sub));

            group = std::move(candidate);
            return true;
        }
    } // namespace

    RenderPassPlanResult
    PlanRenderPasses(const FrameGraphData &data, const FrameGraphAnalysis &analysis, const RenderPassMergePolicy &policy) noexcept
    {
        RenderPassPlan plan;
        plan.memorylessImages.assign(data.images.size(), 0u);
        plan.transientInputAttachmentImages.assign(data.images.size(), 0u);

        // Validate backend capability for tile-local input attachments up front.
        for (const uint32_t passIndex : analysis.livePasses) {
            const auto *raster = std::get_if<FrameRasterPass>(&data.passes[passIndex]);
            if (!raster)
                continue;
            if (!raster->inputAttachments.empty() && !policy.allowInputAttachments)
                return FrameError{FrameErrorCode::UNSUPPORTED, "Backend does not support tile-local input attachments"};
            for (const auto &in : raster->inputAttachments) {
                const auto &img = data.images[in.image.index];
                if (img.descriptor.format == PixelFormat::D32 && !policy.allowDepthInputAttachment)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Backend does not support depth input attachments"};
                if (img.transient)
                    plan.transientInputAttachmentImages[in.image.index] = 1u;
            }
        }

        // Precompute raster signatures for live passes.
        std::vector<RasterSignature> liveSigs(analysis.livePasses.size());
        for (size_t i = 0; i < analysis.livePasses.size(); ++i)
            liveSigs[i] = ExtractRasterSignature(data, analysis, analysis.livePasses[i]);

        // Stage 1: Dependency-respecting topological clustering.
        plan.scheduledPasses = SchedulePassesForLocality(data, analysis, liveSigs, policy);

        // Recompute buffer & image lifetimes in scheduled execution-slot indices [0..N] so
        // FrameTransientPool::Acquire() aliasing matches actual GPU execution order.
        const uint32_t passCount = static_cast<uint32_t>(plan.scheduledPasses.size());
        plan.scheduledBufferLifetimes.assign(data.buffers.size(), FrameResourceLifetime{});
        plan.scheduledImageLifetimes.assign(data.images.size(), FrameResourceLifetime{});
        for (uint32_t slot = 0; slot < passCount; ++slot) {
            const uint32_t logical = plan.scheduledPasses[slot];
            for (const auto &use : analysis.passResourceUses[logical].buffers) {
                auto &lt = plan.scheduledBufferLifetimes[use.range.buffer.index];
                lt.first = std::min(lt.first, slot);
                lt.last  = std::max(lt.last, slot);
            }
            for (const auto &use : analysis.passResourceUses[logical].images) {
                auto &lt = plan.scheduledImageLifetimes[use.image.index];
                lt.first = std::min(lt.first, slot);
                lt.last  = std::max(lt.last, slot);
            }
        }
        std::vector<uint8_t> exportedImages(data.images.size(), 0u);
        for (const auto &exp : data.exports) {
            auto &lt = plan.scheduledBufferLifetimes[exp.buffer.index];
            lt.first = std::min(lt.first, passCount);
            lt.last  = std::max(lt.last, passCount);
        }
        for (const auto &exp : data.imageExports) {
            exportedImages[exp.index] = 1u;
            auto &lt                  = plan.scheduledImageLifetimes[exp.index];
            lt.first                  = std::min(lt.first, passCount);
            lt.last                   = std::max(lt.last, passCount);
        }

        // Stage 2: Merge contiguous compatible raster passes into PlannedRenderPasses.
        // Map scheduled slot -> PlannedStep index for later liveness/memoryless queries.
        std::vector<uint32_t> slotRenderPass(passCount, UINT32_MAX);
        PlannedRenderPass     openGroup;
        auto                  flushOpenGroup = [&]() {
            if (openGroup.subpasses.empty())
                return;
            const uint32_t rpIdx = static_cast<uint32_t>(plan.renderPasses.size());
            plan.renderPasses.push_back(std::move(openGroup));
            plan.steps.push_back({true, rpIdx});
            openGroup = {};
        };

        for (uint32_t slot = 0; slot < passCount; ++slot) {
            const uint32_t logical = plan.scheduledPasses[slot];
            const auto    *raster  = std::get_if<FrameRasterPass>(&data.passes[logical]);
            if (!raster) {
                flushOpenGroup();
                plan.steps.push_back({false, logical});
                continue;
            }
            const auto sig = ExtractRasterSignature(data, analysis, logical);
            if (!openGroup.subpasses.empty() && TryAppendSubpass(data, analysis, *raster, sig, logical, policy, openGroup)) {
                slotRenderPass[slot] = static_cast<uint32_t>(plan.renderPasses.size());
                continue;
            }
            flushOpenGroup();
            if (!TryAppendSubpass(data, analysis, *raster, sig, logical, policy, openGroup))
                return FrameError{FrameErrorCode::UNSUPPORTED, "Raster pass cannot fit backend render pass attachment constraints"};
            slotRenderPass[slot] = static_cast<uint32_t>(plan.renderPasses.size());
        }
        flushOpenGroup();

        // Compute per-subpass dead-store liveness & pPreserveAttachments; a transient subresource
        // stays live only if exported or read by a scheduled pass after the RenderPass's final slot.
        std::vector<uint32_t> rpLastSlot(plan.renderPasses.size(), 0);
        for (uint32_t slot = 0; slot < passCount; ++slot)
            if (slotRenderPass[slot] != UINT32_MAX)
                rpLastSlot[slotRenderPass[slot]] = slot;

        auto hasDownstreamReader = [&](uint32_t imageIndex, uint32_t subresource, uint32_t afterSlot) -> bool {
            if (exportedImages[imageIndex])
                return true;
            const auto    &desc  = data.images[imageIndex].descriptor;
            const uint32_t mip   = subresource % desc.mipLevels;
            const uint32_t layer = subresource / desc.mipLevels;
            const ImageSubRange cell{mip, 1, layer, 1};
            for (uint32_t s = afterSlot + 1; s < passCount; ++s) {
                const uint32_t logical = plan.scheduledPasses[s];
                for (const auto &use : analysis.passResourceUses[logical].images) {
                    if (use.image.index != imageIndex || !SubrangesOverlap(use.range, cell))
                        continue;
                    if (use.access != FrameAccessMode::WRITE)
                        return true;
                }
            }
            return false;
        };

        for (uint32_t rpIdx = 0; rpIdx < plan.renderPasses.size(); ++rpIdx) {
            auto &rp = plan.renderPasses[rpIdx];
            if (rp.subpasses.size() > 1) {
                ++plan.mergedRenderPasses;
                plan.mergedSubpasses += static_cast<uint32_t>(rp.subpasses.size());
            }
            // Dead-store elision for transient attachments dead after the RenderPass.
            if (policy.elideDeadTransientStores) {
                for (auto &att : rp.attachments) {
                    if (att.image == GraphImageHandle{} || !data.images[att.image.index].transient || att.store != StoreOp::STORE)
                        continue;
                    if (att.isDepth && att.isReadOnly)
                        continue;
                    if (!hasDownstreamReader(att.image.index, att.subresource, rpLastSlot[rpIdx])) {
                        att.store = StoreOp::DONT_CARE;
                        ++plan.elidedStoreOps;
                    }
                }
            }
            // Compute pPreserveAttachments for multi-subpass RenderPasses.
            if (rp.subpasses.size() > 1) {
                const uint32_t attCount = static_cast<uint32_t>(rp.attachments.size());
                const uint32_t subCount = static_cast<uint32_t>(rp.subpasses.size());
                std::vector<uint32_t> firstUse(attCount, UINT32_MAX), lastUse(attCount, 0);
                std::vector<std::vector<uint8_t>> usedInSub(subCount, std::vector<uint8_t>(attCount, 0u));
                for (uint32_t s = 0; s < subCount; ++s) {
                    const auto &sub  = rp.subpasses[s];
                    auto        mark = [&](uint32_t a) {
                        if (a >= attCount)
                            return;
                        usedInSub[s][a] = 1u;
                        firstUse[a]     = std::min(firstUse[a], s);
                        lastUse[a]      = std::max(lastUse[a], s);
                    };
                    for (uint32_t a : sub.colorAttachments)
                        mark(a);
                    for (uint32_t a : sub.colorResolveAttachments)
                        mark(a);
                    for (uint32_t a : sub.inputAttachments)
                        mark(a);
                    mark(sub.depthAttachment);
                    mark(sub.depthResolveAttachment);
                }
                for (uint32_t s = 0; s < subCount; ++s) {
                    for (uint32_t a = 0; a < attCount; ++a) {
                        if (usedInSub[s][a] || firstUse[a] == UINT32_MAX || s <= firstUse[a])
                            continue;
                        if (s < lastUse[a] || rp.attachments[a].store == StoreOp::STORE)
                            rp.subpasses[s].preserveAttachments.push_back(a);
                    }
                }
            }
        }

        // Stage 3: Auto-derive Memoryless transient images confined to a single PlannedRenderPass.
        if (policy.supportsMemoryless) {
            std::vector<uint32_t> uniqueRenderPass(data.images.size(), UINT32_MAX);
            std::vector<uint8_t>  disqualified(data.images.size(), 0u);
            for (uint32_t i = 0; i < data.images.size(); ++i) {
                if (!data.images[i].transient || exportedImages[i])
                    disqualified[i] = 1u;
            }
            for (uint32_t slot = 0; slot < passCount; ++slot) {
                const uint32_t logical = plan.scheduledPasses[slot];
                const uint32_t rpIdx   = slotRenderPass[slot];
                for (const auto &use : analysis.passResourceUses[logical].images) {
                    const uint32_t img = use.image.index;
                    if (disqualified[img])
                        continue;
                    const bool tileOnlyKind = use.kind == FrameImageUseKind::COLOR_ATTACHMENT ||
                                              use.kind == FrameImageUseKind::DEPTH_ATTACHMENT ||
                                              use.kind == FrameImageUseKind::INPUT_ATTACHMENT;
                    if (rpIdx == UINT32_MAX || !tileOnlyKind) {
                        disqualified[img] = 1u;
                        continue;
                    }
                    if (uniqueRenderPass[img] == UINT32_MAX)
                        uniqueRenderPass[img] = rpIdx;
                    else if (uniqueRenderPass[img] != rpIdx)
                        disqualified[img] = 1u;
                }
            }
            for (uint32_t rpIdx = 0; rpIdx < plan.renderPasses.size(); ++rpIdx) {
                for (const auto &att : plan.renderPasses[rpIdx].attachments) {
                    if (att.image == GraphImageHandle{})
                        continue;
                    const uint32_t img = att.image.index;
                    if (disqualified[img])
                        continue;
                    if (att.isResolve || att.load == LoadOp::LOAD || att.store != StoreOp::DONT_CARE)
                        disqualified[img] = 1u;
                }
            }
            for (uint32_t i = 0; i < data.images.size(); ++i) {
                if (!disqualified[i] && uniqueRenderPass[i] != UINT32_MAX) {
                    plan.memorylessImages[i] = 1u;
                    ++plan.memorylessImageCount;
                    plan.memorylessSavedBytes += EstimateImageLogicalBytes(data.images[i].descriptor);
                }
            }
            for (auto &rp : plan.renderPasses) {
                for (auto &att : rp.attachments)
                    if (att.image != GraphImageHandle{} && plan.memorylessImages[att.image.index])
                        att.memoryless = true;
            }
        }

        return plan;
    }

} // namespace sky::aurora
