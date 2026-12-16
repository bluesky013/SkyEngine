#include "VulkanFrameCompiler.h"
#include "VulkanFramebufferCache.h"
#include "VulkanGraphResources.h"
#include <VulkanConversion.h>
#include <VulkanDevice.h>
#include <algorithm>
#include <array>
#include <common/FrameObjectCache.h>
#include <common/RenderPassPlanner.h>
#include <core/profile/Profiler.h>
#include <cstdint>
#include <optional>
#include <rdg/VulkanDeviceFrameContext.h>
#include <vector>

namespace sky::aurora {
    namespace {
        struct DynamicClearSubresource {
            VkExtent2D                extent{};
            bool                      isDepth = false;
            VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        };
        struct DynamicClearStep {
            uint32_t                             logicalPass = UINT32_MAX;
            VulkanBarriers                       before;
            std::vector<DynamicClearSubresource> clears;
            void                                 Encode(const VulkanDeviceFunctions &fn,
                                                        VkCommandBuffer              command,
                                                        VkQueryPool                  pool,
                                                        uint32_t                     querySlot) const noexcept
            {
                before.Encode(fn, command);
                const bool profiled = pool && querySlot != UINT32_MAX;
                if (profiled)
                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot);
                for (const auto &sub : clears) {
                    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
                    info.renderArea.extent    = sub.extent;
                    info.layerCount           = 1;
                    info.colorAttachmentCount = sub.isDepth ? 0 : 1;
                    info.pColorAttachments    = sub.isDepth ? nullptr : &sub.attachment;
                    info.pDepthAttachment     = sub.isDepth ? &sub.attachment : nullptr;
                    fn.vkCmdBeginRendering(command, &info);
                    fn.vkCmdEndRendering(command);
                }
                if (profiled)
                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot + 1);
            }
        };
        struct DynamicSubpass {
            uint32_t                   logicalPass        = 0;
            VulkanDynamicLocalReadInfo localRead{};
            bool                       needsBarrierBefore = false;
            VkPipelineStageFlags2      barrierSrcStage    = 0;
            VkAccessFlags2             barrierSrcAccess   = 0;
            VkPipelineStageFlags2      barrierDstStage    = 0;
            VkAccessFlags2             barrierDstAccess   = 0;
            std::vector<VulkanDraw>    draws;
            VulkanFragmentRange        fragments;
        };
        struct DynamicRasterStep {
            VulkanBarriers                                               before;
            std::array<VkRenderingAttachmentInfo, MAX_COLOR_ATTACHMENTS> colors{};
            uint32_t                                                     colorCount = 0;
            VkRenderingAttachmentInfo                                    depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            VkExtent2D                                                   extent{};
            bool                                                         requiresInline    = false;
            bool                                                         hasMemoryless     = false;
            uint32_t                                                     splitBarrierCount = 0;
            std::vector<DynamicSubpass>                                  subpasses;
        };
        class VulkanDynamicRenderingEncoder final : public VulkanFrameEncoder {
        public:
            void Encode(const VulkanDeviceFunctions     &fn,
                        VkCommandBuffer                  command,
                        CommandBuffer                   &rhi,
                        std::span<const VkCommandBuffer> fragments) noexcept override
            {
                for (const auto &step : steps) {
                    if (const auto *copy = std::get_if<VulkanTransferStep>(&step)) {
                        copy->Encode(fn, command, profilePool, QuerySlot(copy->profilePass));
                        continue;
                    }
                    if (const auto *compute = std::get_if<VulkanComputeStep>(&step)) {
                        compute->Encode(fn, command, profilePool, QuerySlot(compute->profilePass));
                        continue;
                    }
                    if (const auto *custom = std::get_if<VulkanCustomStep>(&step)) {
                        if (auto result = custom->Encode(fn, command, rhi, profilePool, QuerySlot(custom->profilePass));
                            auto *error = std::get_if<FrameError>(&result)) {
                            encodeError = std::move(*error);
                            return;
                        }
                        continue;
                    }
                    if (const auto *clear = std::get_if<DynamicClearStep>(&step)) {
                        clear->Encode(fn, command, profilePool, QuerySlot(clear->logicalPass));
                        continue;
                    }
                    const auto &raster = std::get<DynamicRasterStep>(step);
                    bool        hasSecondary = false;
                    if (!fragments.empty() && !raster.requiresInline) {
                        for (const auto &sub : raster.subpasses) {
                            if (sub.fragments.count > 0) {
                                hasSecondary = true;
                                break;
                            }
                        }
                    }
                    const bool inlineCommands = !hasSecondary;
                    raster.before.Encode(fn, command);
                    const bool singleSubpass = raster.subpasses.size() == 1;
                    const uint32_t singleQuerySlot =
                        (singleSubpass && inlineCommands) ? QuerySlot(raster.subpasses[0].logicalPass) : UINT32_MAX;
                    if (profilePool && singleQuerySlot != UINT32_MAX)
                        fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, singleQuerySlot);

                    if (inlineCommands) {
                        VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
                        info.renderArea.extent    = raster.extent;
                        info.layerCount           = 1;
                        info.colorAttachmentCount = raster.colorCount;
                        info.pColorAttachments    = raster.colorCount ? raster.colors.data() : nullptr;
                        info.pDepthAttachment     = raster.depth.imageView ? &raster.depth : nullptr;
                        fn.vkCmdBeginRendering(command, &info);
                        bool mappingActive = false;
                        for (size_t s = 0; s < raster.subpasses.size(); ++s) {
                            const auto &sub = raster.subpasses[s];
                            if (sub.needsBarrierBefore) {
                                VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                                barrier.srcStageMask  = sub.barrierSrcStage;
                                barrier.srcAccessMask = sub.barrierSrcAccess;
                                barrier.dstStageMask  = sub.barrierDstStage;
                                barrier.dstAccessMask = sub.barrierDstAccess;
                                VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                                dep.dependencyFlags    = VK_DEPENDENCY_BY_REGION_BIT;
                                dep.memoryBarrierCount = 1;
                                dep.pMemoryBarriers    = &barrier;
                                fn.vkCmdPipelineBarrier2(command, &dep);
                            }
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
                            if (sub.localRead.enabled || mappingActive) {
                                VkRenderingAttachmentLocationInfoKHR locInfo{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO_KHR};
                                locInfo.colorAttachmentCount      = raster.colorCount;
                                locInfo.pColorAttachmentLocations = raster.colorCount ? sub.localRead.colorLocations.data() : nullptr;
                                fn.vkCmdSetRenderingAttachmentLocations(command, &locInfo);

                                VkRenderingInputAttachmentIndexInfoKHR inInfo{VK_STRUCTURE_TYPE_RENDERING_INPUT_ATTACHMENT_INDEX_INFO_KHR};
                                inInfo.colorAttachmentCount         = raster.colorCount;
                                inInfo.pColorAttachmentInputIndices = raster.colorCount ? sub.localRead.colorInputIndices.data() : nullptr;
                                inInfo.pDepthInputAttachmentIndex   = sub.localRead.hasDepthInputIndex ? &sub.localRead.depthInputIndex : nullptr;
                                fn.vkCmdSetRenderingInputAttachmentIndices(command, &inInfo);
                                mappingActive = true;
                            }
#endif
                            const uint32_t subQuery = !singleSubpass ? QuerySlot(sub.logicalPass) : UINT32_MAX;
                            if (profilePool && subQuery != UINT32_MAX)
                                fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, subQuery);
                            EncodeVulkanDraws(fn, command, raster.extent, sub.draws);
                            if (profilePool && subQuery != UINT32_MAX)
                                fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, subQuery + 1);
                        }
                        fn.vkCmdEndRendering(command);
                    } else {
                        // Partition secondary and inline subpasses into separate vkCmdBeginRendering blocks;
                        // emit timestamps for leading/trailing empty subpasses outside rendering to avoid empty splits.
                        struct RenderRun {
                            size_t first     = 0;
                            size_t last      = 0;
                            bool   secondary = false;
                        };
                        size_t firstActive = raster.subpasses.size();
                        size_t lastActive  = 0;
                        for (size_t s = 0; s < raster.subpasses.size(); ++s) {
                            if (raster.subpasses[s].fragments.count > 0 || !raster.subpasses[s].draws.empty()) {
                                firstActive = std::min(firstActive, s);
                                lastActive  = s + 1;
                            }
                        }
                        if (profilePool) {
                            for (size_t s = 0; s < firstActive; ++s) {
                                const uint32_t subQuery = QuerySlot(raster.subpasses[s].logicalPass);
                                if (subQuery != UINT32_MAX) {
                                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, subQuery);
                                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, subQuery + 1);
                                }
                            }
                        }
                        std::vector<RenderRun> runs;
                        for (size_t s = firstActive; s < lastActive; ++s) {
                            const auto &sub         = raster.subpasses[s];
                            const bool  isSecondary = sub.fragments.count > 0;
                            const bool  hasInline =
                                !isSecondary && (!sub.draws.empty() || (profilePool && QuerySlot(sub.logicalPass) != UINT32_MAX));
                            if (!isSecondary && !hasInline)
                                continue;
                            if (!runs.empty() && runs.back().secondary == isSecondary) {
                                runs.back().last = s + 1;
                            } else {
                                runs.push_back({s, s + 1, isSecondary});
                            }
                        }
                        const bool writableDepth =
                            raster.depth.imageView != VK_NULL_HANDLE && raster.depth.imageLayout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
                        for (size_t r = 0; r < runs.size(); ++r) {
                            if (r > 0) {
                                VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                                if (raster.colorCount > 0) {
                                    barrier.srcStageMask |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                                    barrier.srcAccessMask |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                                    barrier.dstStageMask |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                                    barrier.dstAccessMask |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                                }
                                if (writableDepth) {
                                    barrier.srcStageMask |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                                    barrier.srcAccessMask |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                                    barrier.dstStageMask |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                                    barrier.dstAccessMask |=
                                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                                }
                                if (barrier.srcStageMask) {
                                    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                                    dep.memoryBarrierCount = 1;
                                    dep.pMemoryBarriers    = &barrier;
                                    fn.vkCmdPipelineBarrier2(command, &dep);
                                }
                            }
                            auto runColors = raster.colors;
                            auto runDepth  = raster.depth;
                            if (r > 0) {
                                for (uint32_t c = 0; c < raster.colorCount; ++c)
                                    runColors[c].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                                if (runDepth.imageView)
                                    runDepth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                            }
                            if (r + 1 < runs.size()) {
                                for (uint32_t c = 0; c < raster.colorCount; ++c) {
                                    runColors[c].storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
                                    runColors[c].resolveMode      = VK_RESOLVE_MODE_NONE;
                                    runColors[c].resolveImageView = VK_NULL_HANDLE;
                                }
                                if (writableDepth)
                                    runDepth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                                if (runDepth.imageView) {
                                    runDepth.resolveMode      = VK_RESOLVE_MODE_NONE;
                                    runDepth.resolveImageView = VK_NULL_HANDLE;
                                }
                            }
                            VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
                            info.flags                = runs[r].secondary ? VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT : 0;
                            info.renderArea.extent    = raster.extent;
                            info.layerCount           = 1;
                            info.colorAttachmentCount = raster.colorCount;
                            info.pColorAttachments    = raster.colorCount ? runColors.data() : nullptr;
                            info.pDepthAttachment     = runDepth.imageView ? &runDepth : nullptr;
                            fn.vkCmdBeginRendering(command, &info);
                            if (runs[r].secondary) {
                                for (size_t s = runs[r].first; s < runs[r].last; ++s) {
                                    const auto &sub = raster.subpasses[s];
                                    if (sub.fragments.count > 0)
                                        fn.vkCmdExecuteCommands(command, sub.fragments.count, fragments.data() + sub.fragments.first);
                                }
                            } else {
                                for (size_t s = runs[r].first; s < runs[r].last; ++s) {
                                    const auto    &sub      = raster.subpasses[s];
                                    const uint32_t subQuery = QuerySlot(sub.logicalPass);
                                    if (profilePool && subQuery != UINT32_MAX)
                                        fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, subQuery);
                                    EncodeVulkanDraws(fn, command, raster.extent, sub.draws);
                                    if (profilePool && subQuery != UINT32_MAX)
                                        fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, subQuery + 1);
                                }
                            }
                            fn.vkCmdEndRendering(command);
                        }
                        if (profilePool) {
                            for (size_t s = lastActive; s < raster.subpasses.size(); ++s) {
                                const uint32_t subQuery = QuerySlot(raster.subpasses[s].logicalPass);
                                if (subQuery != UINT32_MAX) {
                                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, subQuery);
                                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, subQuery + 1);
                                }
                            }
                        }
                    }
                    if (profilePool && singleQuerySlot != UINT32_MAX)
                        fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, singleQuerySlot + 1);
                }
                finalBarriers.Encode(fn, command);
            }
            void EncodeFragment(const VulkanDeviceFunctions &fn,
                                VkCommandBuffer              command,
                                const VulkanRasterPassPlan  &pass,
                                const VulkanEncodeTask      &task) const noexcept override
            {
                const auto    &raster    = std::get<DynamicRasterStep>(steps[pass.nativeScope]);
                const uint32_t subpass   = std::get<VulkanRenderingInheritance>(pass.inheritance).subpass;
                const uint32_t querySlot = QuerySlot(pass.logicalPass);
                if (profilePool && querySlot != UINT32_MAX && task.firstDraw == 0)
                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, querySlot);
                EncodeVulkanDraws(fn, command, raster.extent,
                                  std::span<const VulkanDraw>(raster.subpasses[subpass].draws).subspan(task.firstDraw, task.drawCount));
                if (profilePool && querySlot != UINT32_MAX && task.firstDraw + task.drawCount == raster.subpasses[subpass].draws.size())
                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, querySlot + 1);
            }
            std::vector<std::variant<VulkanTransferStep, DynamicRasterStep, VulkanComputeStep, VulkanCustomStep, DynamicClearStep>> steps;
            VulkanBarriers                                                                                                          finalBarriers;
        };

        uint64_t HashLocalReadScope(const VulkanDynamicLocalReadInfo &info) noexcept
        {
            uint64_t h = 0x517cc1b727220a95ull;
            h          = detail::MixHash64(h, info.colorAttachmentCount);
            for (uint32_t i = 0; i < info.colorAttachmentCount; ++i) {
                h = detail::MixHash64(h, info.colorLocations[i]);
                h = detail::MixHash64(h, info.colorInputIndices[i]);
            }
            h = detail::MixHash64(h, info.hasDepthInputIndex ? 1ull : 0ull);
            h = detail::MixHash64(h, info.depthInputIndex);
            return h ? h : 1ull;
        }
    } // namespace

    VulkanCompileResult VulkanDynamicRenderingCompiler::Compile(std::shared_ptr<const FrozenFrameGraph> graph,
                                                                VulkanDeviceFrameContext               &context,
                                                                const DeviceFrameLease                 &lease) noexcept
    {
        auto analysis = [&] {
            SKY_PROFILE_NAME("VkCompile::Analyze")
            return AnalyzeFrameGraph(*graph);
        }();
        if (auto *error = std::get_if<FrameError>(&analysis))
            return std::move(*error);
        const auto &semantic = std::get<FrameGraphAnalysis>(analysis);
        if (semantic.livePasses.empty() && semantic.usedBuffers.empty() && semantic.usedImages.empty())
            return FrameNoWork{};
        const auto &data = graph->GetData();

        const auto           &caps         = device.GetCapability();
        const bool            hasLocalRead = caps.supportsTileLocalRead;
        RenderPassMergePolicy dynPolicy{};
        dynPolicy.allowPassClustering             = hasLocalRead;
        dynPolicy.allowSubpassMerge               = hasLocalRead;
        dynPolicy.allowInputAttachments           = hasLocalRead;
        dynPolicy.allowDepthInputAttachment       = caps.supportsDepthTileLocalRead;
        dynPolicy.allowIndependentOutputRemapping = !caps.tileLocalReadRequiresAlignedSlots;
        dynPolicy.allowSparseColorSlots           = hasLocalRead;
        dynPolicy.allowTailResolveMerge           = false;
        dynPolicy.supportsMemoryless              = caps.supportsMemoryless;
        dynPolicy.elideDeadTransientStores        = true;
        dynPolicy.maxColorAttachments             = MAX_COLOR_ATTACHMENTS;
        dynPolicy.maxTotalAttachments             = MAX_VULKAN_RENDER_PASS_ATTACHMENTS;
        dynPolicy.maxTileColorBytesPerPixel       = caps.maxTileColorBytesPerPixel;
        auto planned = PlanRenderPasses(data, semantic, dynPolicy);
        if (auto *error = std::get_if<FrameError>(&planned))
            return std::move(*error);
        const auto &rpPlan = std::get<RenderPassPlan>(planned);

        FrameTransientAcquireHints hints{rpPlan.scheduledBufferLifetimes, rpPlan.scheduledImageLifetimes, rpPlan.memorylessImages,
                                         rpPlan.transientInputAttachmentImages};
        VulkanGraphResources       resources(device, data, lease.context.deviceEpoch);
        if (auto error = resources.Resolve(semantic, &hints))
            return std::move(*error);

        auto encoder               = std::make_unique<VulkanDynamicRenderingEncoder>();
        auto plan                  = std::make_unique<VulkanCompiledFrame>();
        plan->livePasses           = rpPlan.scheduledPasses;
        plan->finalImageContents   = semantic.finalImageContents;
        plan->mergedRenderPasses   = rpPlan.mergedRenderPasses;
        plan->mergedSubpasses      = rpPlan.mergedSubpasses;
        plan->memorylessImages     = rpPlan.memorylessImageCount;
        plan->memorylessSavedBytes = rpPlan.memorylessSavedBytes;
        plan->elidedStoreOps       = rpPlan.elidedStoreOps;

        std::vector<uint32_t> rasterDrawCounts;
        for (const auto &plannedStep : rpPlan.steps) {
            if (!plannedStep.isRenderPass) {
                const uint32_t index = plannedStep.index;
                const auto    &pass  = data.passes[index];
                if (const auto *clear = std::get_if<ClearImagePass>(&pass)) {
                    auto       *image   = resources.images[clear->image.index];
                    const auto &desc    = image->GetDescriptor();
                    const bool  isDepth = desc.format == PixelFormat::D32;
                    DynamicClearStep step;
                    step.logicalPass = clear->profileLabel.empty() ? UINT32_MAX : index;
                    resources.ImageBarrier(clear->image.index, isDepth ? ImageLayout::DEPTH_STENCIL_ATTACHMENT : ImageLayout::COLOR_ATTACHMENT,
                                           step.before, clear->range);
                    step.clears.reserve(static_cast<size_t>(clear->range.layers) * clear->range.levels);
                    for (uint32_t layer = clear->range.baseLayer; layer < clear->range.baseLayer + clear->range.layers; ++layer) {
                        for (uint32_t mip = clear->range.baseLevel; mip < clear->range.baseLevel + clear->range.levels; ++mip) {
                            auto view = resources.AttachmentView(clear->image, {mip, layer});
                            if (auto *error = std::get_if<FrameError>(&view))
                                return std::move(*error);
                            DynamicClearSubresource sub;
                            sub.extent                 = {std::max(1u, desc.extent.width >> mip), std::max(1u, desc.extent.height >> mip)};
                            sub.isDepth                = isDepth;
                            sub.attachment.imageView   = std::get<VkImageView>(view);
                            sub.attachment.imageLayout = isDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                                                 : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                            sub.attachment.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
                            sub.attachment.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
                            if (isDepth) {
                                sub.attachment.clearValue.depthStencil = {clear->depth, 0};
                            } else {
                                for (uint32_t c = 0; c < 4; ++c)
                                    sub.attachment.clearValue.color.float32[c] = clear->color.color.float32[c];
                            }
                            step.clears.push_back(sub);
                        }
                    }
                    encoder->steps.emplace_back(std::move(step));
                    continue;
                }
                if (auto error = LowerVulkanNonRasterPass(device, context, lease, resources, semantic.passResourceUses[index], index, pass,
                                                          encoder->steps))
                    return std::move(*error);
                continue;
            }

            const auto    &rp           = rpPlan.renderPasses[plannedStep.index];
            const uint32_t subpassCount = static_cast<uint32_t>(rp.subpasses.size());

            DynamicRasterStep step;
            step.extent     = {rp.extent.width, rp.extent.height};
            step.colorCount = rp.colorAttachmentCount;
            for (const auto &att : rp.attachments)
                if (att.memoryless)
                    step.hasMemoryless = true;

            uint32_t                depthAttIdx = UINT32_MAX;
            std::optional<uint32_t> readOnlyDepthPhysical;
            for (uint32_t a = rp.colorAttachmentCount; a < rp.attachments.size(); ++a) {
                if (rp.attachments[a].isDepth && !rp.attachments[a].isResolve) {
                    depthAttIdx = a;
                    if (rp.attachments[a].isReadOnly)
                        readOnlyDepthPhysical = resources.bindings.imageBacking[rp.attachments[a].image.index];
                    break;
                }
            }
            for (const auto &sub : rp.subpasses) {
                if (auto error = resources.RasterInputs(semantic.passResourceUses[sub.logicalPass], step.before, readOnlyDepthPhysical))
                    return std::move(*error);
            }

            std::vector<uint8_t> writtenAsColor(rp.colorAttachmentCount, 0u);
            for (const auto &sub : rp.subpasses)
                for (const uint32_t cIdx : sub.colorAttachments)
                    if (cIdx != UINT32_MAX)
                        writtenAsColor[cIdx] = 1u;

            AttachmentFormat unionFormat{};
            unionFormat.numColors    = rp.colorAttachmentCount;
            unionFormat.sampleCount  = rp.samples;
            unionFormat.depthStencil = depthAttIdx != UINT32_MAX ? PixelFormat::D32 : PixelFormat::UNDEFINED;

            VulkanRenderingInheritance baseInheritance{};
            baseInheritance.colorAttachmentCount = rp.colorAttachmentCount;
            baseInheritance.samples              = FromSampleCount(rp.samples);
            baseInheritance.depthFormat          = depthAttIdx != UINT32_MAX ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;

            for (uint32_t u = 0; u < rp.colorAttachmentCount; ++u) {
                const auto &pa    = rp.attachments[u];
                auto       *image = resources.images[pa.image.index];
                const auto &desc  = image->GetDescriptor();
                if (writtenAsColor[u] && !desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Color attachment lacks RENDER_TARGET usage"};
                if (pa.usedAsInput && !desc.usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Input attachment lacks INPUT_ATTACHMENT usage"};
                auto vkView = resources.AttachmentView(pa.image, pa.view);
                if (auto *error = std::get_if<FrameError>(&vkView))
                    return std::move(*error);

                VkImageLayout layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
                if (pa.usedAsInput)
                    layout = VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR;
#endif
                resources.ImageBarrier(pa.image.index, layout, step.before, {pa.view.mip, 1, pa.view.layer, 1});

                auto &info       = step.colors[u];
                info             = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                info.imageView   = std::get<VkImageView>(vkView);
                info.imageLayout = layout;
                info.loadOp      = FromLoadOp(pa.load);
                info.storeOp     = FromStoreOp(pa.store);
                for (uint32_t c = 0; c < 4; ++c)
                    info.clearValue.color.float32[c] = pa.clear.color.float32[c];
                unionFormat.colors[u]           = desc.format;
                baseInheritance.colorFormats[u] = image->GetVkFormat();

                // Single-subpass resolve (allowTailResolveMerge == false on dynamic rendering).
                if (subpassCount == 1) {
                    const auto &sub0 = rp.subpasses[0];
                    for (size_t i = 0; i < sub0.colorAttachments.size(); ++i) {
                        if (sub0.colorAttachments[i] == u && sub0.colorResolveAttachments[i] != UINT32_MAX) {
                            const auto &ra          = rp.attachments[sub0.colorResolveAttachments[i]];
                            auto        resolveView = resources.AttachmentView(ra.image, ra.view);
                            if (auto *error = std::get_if<FrameError>(&resolveView))
                                return std::move(*error);
                            resources.ImageBarrier(ra.image.index, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, step.before,
                                                   {ra.view.mip, 1, ra.view.layer, 1});
                            info.resolveMode        = VK_RESOLVE_MODE_AVERAGE_BIT;
                            info.resolveImageView   = std::get<VkImageView>(resolveView);
                            info.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                        }
                    }
                }
            }

            bool depthUsesLocalRead = false;
            if (depthAttIdx != UINT32_MAX) {
                const auto &da    = rp.attachments[depthAttIdx];
                auto       *depth = resources.images[da.image.index];
                if (!depth->GetDescriptor().usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Depth attachment lacks DEPTH_STENCIL usage"};
                if (da.usedAsInput && !depth->GetDescriptor().usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Depth input attachment lacks INPUT_ATTACHMENT usage"};
                auto depthView = resources.AttachmentView(da.image, da.view);
                if (auto *error = std::get_if<FrameError>(&depthView))
                    return std::move(*error);

                VkImageLayout vkDepthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                if (da.isReadOnly) {
                    vkDepthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
                } else if (da.usedAsInput) {
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
                    vkDepthLayout      = VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR;
                    depthUsesLocalRead = true;
#endif
                }
                resources.ImageBarrier(da.image.index, vkDepthLayout, step.before, {da.view.mip, 1, da.view.layer, 1});
                step.depth.imageView               = std::get<VkImageView>(depthView);
                step.depth.imageLayout             = vkDepthLayout;
                step.depth.loadOp                  = FromLoadOp(da.load);
                step.depth.storeOp                 = (da.isReadOnly && device.HasStoreOpNone()) ? VK_ATTACHMENT_STORE_OP_NONE : FromStoreOp(da.store);
                step.depth.clearValue.depthStencil = {da.depthClear, 0};

                if (subpassCount == 1 && rp.subpasses[0].depthResolveAttachment != UINT32_MAX) {
                    const auto &ra           = rp.attachments[rp.subpasses[0].depthResolveAttachment];
                    auto        resolvedView = resources.AttachmentView(ra.image, ra.view);
                    if (auto *error = std::get_if<FrameError>(&resolvedView))
                        return std::move(*error);
                    resources.ImageBarrier(ra.image.index, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, step.before,
                                           {ra.view.mip, 1, ra.view.layer, 1});
                    step.depth.resolveMode        = ra.depthResolveMode == DepthResolveMode::MINIMUM ? VK_RESOLVE_MODE_MIN_BIT : VK_RESOLVE_MODE_MAX_BIT;
                    step.depth.resolveImageView   = std::get<VkImageView>(resolvedView);
                    step.depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                }
            }

            VulkanInputAttachmentContext inputCtx{};
            inputCtx.dynamicLocalRead   = hasLocalRead;
            inputCtx.depthUsesLocalRead = depthUsesLocalRead;

            bool anyPriorColorWrite = false;
            bool anyPriorDepthWrite = false;
            step.subpasses.reserve(subpassCount);
            const uint32_t stepIndex = static_cast<uint32_t>(encoder->steps.size());
            for (uint32_t s = 0; s < subpassCount; ++s) {
                const auto &plannedSub = rp.subpasses[s];
                const auto &rasterPass = std::get<FrameRasterPass>(data.passes[plannedSub.logicalPass]);
                const auto  subColors  = std::get<ResolvedRasterColors>(ResolveColorAttachments(rasterPass));

                DynamicSubpass sub;
                sub.logicalPass                    = plannedSub.logicalPass;
                sub.localRead.colorAttachmentCount = rp.colorAttachmentCount;
                sub.localRead.colorLocations.fill(VK_ATTACHMENT_UNUSED);
                sub.localRead.colorInputIndices.fill(VK_ATTACHMENT_UNUSED);
                bool subWritesColor = false;
                for (uint32_t loc = 0; loc < plannedSub.colorAttachments.size(); ++loc) {
                    const uint32_t attIdx = plannedSub.colorAttachments[loc];
                    if (attIdx != UINT32_MAX) {
                        sub.localRead.colorLocations[attIdx] = loc;
                        subWritesColor                       = true;
                    }
                }

                bool hasInput = false;
                for (uint32_t slot = 0; slot < plannedSub.inputAttachments.size(); ++slot) {
                    const uint32_t attIdx = plannedSub.inputAttachments[slot];
                    if (attIdx == UINT32_MAX)
                        continue;
                    hasInput = true;
                    if (rp.attachments[attIdx].isDepth) {
                        sub.localRead.hasDepthInputIndex = true;
                        sub.localRead.depthInputIndex    = slot;
                    } else {
                        sub.localRead.colorInputIndices[attIdx] = slot;
                    }
                }

                bool isIdentity = !hasInput;
                if (isIdentity) {
                    for (uint32_t u = 0; u < rp.colorAttachmentCount; ++u) {
                        if (sub.localRead.colorLocations[u] != u) {
                            isIdentity = false;
                            break;
                        }
                    }
                }
                sub.localRead.enabled = !isIdentity;

                // Insert a BY_REGION memory barrier when reading tile outputs written earlier or in-place.
                if (hasInput || plannedSub.hasColorLocalRead) {
                    VkPipelineStageFlags2 srcStage  = 0;
                    VkAccessFlags2        srcAccess = 0;
                    VkPipelineStageFlags2 dstStage  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                    VkAccessFlags2        dstAccess = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
                    if (anyPriorColorWrite || plannedSub.hasColorLocalRead) {
                        srcStage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                        srcAccess |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                    }
                    if (anyPriorDepthWrite && sub.localRead.hasDepthInputIndex) {
                        srcStage |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                        srcAccess |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                    }
                    if (plannedSub.hasColorLocalRead) {
                        dstStage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                        dstAccess |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                    }
                    if (srcStage) {
                        sub.needsBarrierBefore = true;
                        sub.barrierSrcStage    = srcStage;
                        sub.barrierSrcAccess   = srcAccess;
                        sub.barrierDstStage    = dstStage;
                        sub.barrierDstAccess   = dstAccess;
                    }
                }

                // Inline commands inside vkCmdBeginRendering cannot mix with VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT.
                if (sub.localRead.enabled || sub.needsBarrierBefore)
                    step.requiresInline = true;

                VulkanDynamicDrawScope drawScope{};
                drawScope.unionFormat   = unionFormat;
                drawScope.localRead     = sub.localRead;
                drawScope.scopeIdentity = sub.localRead.enabled ? HashLocalReadScope(sub.localRead) : 0;

                auto draws = ResolveVulkanDraws(device, context, lease, resources, rasterPass, subColors, step.extent, nullptr, &drawScope,
                                                &inputCtx);
                if (auto *error = std::get_if<FrameError>(&draws))
                    return std::move(*error);
                sub.draws = std::move(std::get<std::vector<VulkanDraw>>(draws));

                if (subWritesColor)
                    anyPriorColorWrite = true;
                if (plannedSub.depthAttachment != UINT32_MAX && !plannedSub.depthReadOnly)
                    anyPriorDepthWrite = true;

                auto inheritance    = baseInheritance;
                inheritance.subpass = s;
                plan->rasterPasses.push_back({plannedSub.logicalPass, stepIndex, inheritance});
                step.subpasses.push_back(std::move(sub));
            }

            // Record per-subpass draw counts; inline-only steps pass 0 so PlanVulkanDrawChunks keeps them inline.
            for (const auto &sub : step.subpasses)
                rasterDrawCounts.push_back(step.requiresInline ? 0u : static_cast<uint32_t>(sub.draws.size()));
            encoder->steps.emplace_back(std::move(step));
        }

        auto ranges = PlanVulkanDrawChunks(*plan, rasterDrawCounts, context.GetParallelWorkerCount(), context.GetMaxRecordings());
        // Memoryless dynamic rendering scopes cannot split across STORE/LOAD boundaries; keep mixed ones inline.
        bool needsReplan = false;
        for (size_t sIdx = 0; sIdx < encoder->steps.size(); ++sIdx) {
            auto *step = std::get_if<DynamicRasterStep>(&encoder->steps[sIdx]);
            if (!step || step->requiresInline || !step->hasMemoryless || step->subpasses.size() <= 1)
                continue;
            bool anySecondary = false;
            bool anyInline    = false;
            for (size_t i = 0; i < plan->rasterPasses.size(); ++i) {
                if (plan->rasterPasses[i].nativeScope != sIdx)
                    continue;
                if (ranges[i].count > 0)
                    anySecondary = true;
                else
                    anyInline = true;
            }
            if (anySecondary && anyInline) {
                step->requiresInline = true;
                needsReplan          = true;
                for (size_t i = 0; i < plan->rasterPasses.size(); ++i)
                    if (plan->rasterPasses[i].nativeScope == sIdx)
                        rasterDrawCounts[i] = 0u;
            }
        }
        if (needsReplan) {
            plan->encodeTasks.clear();
            ranges = PlanVulkanDrawChunks(*plan, rasterDrawCounts, context.GetParallelWorkerCount(), context.GetMaxRecordings());
        }
        for (size_t i = 0; i < plan->rasterPasses.size(); ++i) {
            auto      &step               = std::get<DynamicRasterStep>(encoder->steps[plan->rasterPasses[i].nativeScope]);
            const auto sub                = std::get<VulkanRenderingInheritance>(plan->rasterPasses[i].inheritance).subpass;
            step.subpasses[sub].fragments = ranges[i];
        }
        if (plan->encodeTasks.size() > 1) {
            for (auto &encodedStep : encoder->steps) {
                auto *step = std::get_if<DynamicRasterStep>(&encodedStep);
                if (!step || step->requiresInline || step->subpasses.size() <= 1)
                    continue;
                const bool writableDepth =
                    step->depth.imageView != VK_NULL_HANDLE && step->depth.imageLayout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
                if (step->colorCount == 0 && !writableDepth)
                    continue;
                bool hasSecondary = false;
                for (const auto &sub : step->subpasses)
                    if (sub.fragments.count > 0)
                        hasSecondary = true;
                if (!hasSecondary)
                    continue;
                std::optional<bool> lastSecondary;
                uint32_t            runCount = 0;
                for (const auto &sub : step->subpasses) {
                    const bool isSecondary = sub.fragments.count > 0;
                    if (!isSecondary && sub.draws.empty())
                        continue;
                    if (!lastSecondary || *lastSecondary != isSecondary) {
                        ++runCount;
                        lastSecondary = isSecondary;
                    }
                }
                if (runCount > 1)
                    step->splitBarrierCount = runCount - 1;
            }
        }

        resources.Finish(semantic, encoder->finalBarriers);
        uint32_t barriers = encoder->finalBarriers.Count();
        for (const auto &step : encoder->steps) {
            barriers += std::visit(
                [](const auto &s) -> uint32_t {
                    uint32_t count = s.before.Count();
                    if constexpr (std::is_same_v<std::decay_t<decltype(s)>, DynamicRasterStep>) {
                        count += s.splitBarrierCount;
                        for (const auto &sub : s.subpasses)
                            if (sub.needsBarrierBefore)
                                ++count;
                    }
                    return count;
                },
                step);
        }
        encoder->totalBarrierCount = barriers;
        plan->resources            = std::move(resources.bindings);
        plan->graph                = std::move(graph);
        plan->encoder              = std::move(encoder);
        return plan;
    }
} // namespace sky::aurora
