#include "VulkanFrameCompiler.h"
#include "VulkanGraphResources.h"
#include <VulkanConversion.h>
#include <VulkanDevice.h>
#include <algorithm>
#include <rdg/VulkanDeviceFrameContext.h>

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
            void                                 Encode(const VulkanDeviceFunctions &fn, VkCommandBuffer command, VkQueryPool pool, uint32_t querySlot) const noexcept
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
        struct DynamicRasterStep {
            uint32_t                                                     logicalPass = 0;
            VulkanBarriers                                               before;
            std::array<VkRenderingAttachmentInfo, MAX_COLOR_ATTACHMENTS> colors{};
            uint32_t                                                     colorCount = 0;
            VkRenderingAttachmentInfo                                    depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            VkExtent2D                                                   extent{};
            std::vector<VulkanDraw>                                      draws;
            VulkanFragmentRange                                          fragments;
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
                    const auto &raster         = std::get<DynamicRasterStep>(step);
                    const bool  inlineCommands = fragments.empty() || !raster.fragments.count;
                    raster.before.Encode(fn, command);
                    const uint32_t querySlot = QuerySlot(raster.logicalPass);
                    if (profilePool && querySlot != UINT32_MAX)
                        fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, querySlot);
                    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
                    info.flags                = inlineCommands ? 0 : VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
                    info.renderArea.extent    = raster.extent;
                    info.layerCount           = 1;
                    info.colorAttachmentCount = raster.colorCount;
                    info.pColorAttachments    = raster.colorCount ? raster.colors.data() : nullptr;
                    info.pDepthAttachment     = raster.depth.imageView ? &raster.depth : nullptr;
                    fn.vkCmdBeginRendering(command, &info);
                    if (inlineCommands)
                        EncodeVulkanDraws(fn, command, raster.extent, raster.draws);
                    else
                        fn.vkCmdExecuteCommands(command, raster.fragments.count, fragments.data() + raster.fragments.first);
                    fn.vkCmdEndRendering(command);
                    if (profilePool && querySlot != UINT32_MAX)
                        fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, querySlot + 1);
                }
                finalBarriers.Encode(fn, command);
            }
            void EncodeFragment(const VulkanDeviceFunctions &fn,
                                VkCommandBuffer              command,
                                const VulkanRasterPassPlan  &pass,
                                const VulkanEncodeTask      &task) const noexcept override
            {
                const auto &raster = std::get<DynamicRasterStep>(steps[pass.nativeScope]);
                EncodeVulkanDraws(fn, command, raster.extent, std::span<const VulkanDraw>(raster.draws).subspan(task.firstDraw, task.drawCount));
            }
            std::vector<std::variant<VulkanTransferStep, DynamicRasterStep, VulkanComputeStep, VulkanCustomStep, DynamicClearStep>> steps;
            VulkanBarriers                                                                                                          finalBarriers;
        };
    } // namespace

    VulkanCompileResult VulkanDynamicRenderingCompiler::Compile(std::shared_ptr<const FrozenFrameGraph> graph,
                                                                VulkanDeviceFrameContext               &context,
                                                                const DeviceFrameLease                 &lease) noexcept
    {
        auto analysis = AnalyzeFrameGraph(*graph);
        if (auto *error = std::get_if<FrameError>(&analysis))
            return std::move(*error);
        const auto &semantic = std::get<FrameGraphAnalysis>(analysis);
        if (semantic.livePasses.empty() && semantic.usedBuffers.empty() && semantic.usedImages.empty())
            return FrameNoWork{};
        const auto &data = graph->GetData();
        for (auto index : semantic.livePasses)
            if (const auto *raster = std::get_if<FrameRasterPass>(&data.passes[index]); raster && raster->colorLocalRead)
                return FrameError{FrameErrorCode::UNSUPPORTED, "Dynamic rendering local read is not enabled"};
        VulkanGraphResources resources(device, data, lease.context.deviceEpoch);
        if (auto error = resources.Resolve(semantic))
            return std::move(*error);
        auto encoder             = std::make_unique<VulkanDynamicRenderingEncoder>();
        auto plan                = std::make_unique<VulkanCompiledFrame>();
        plan->livePasses         = semantic.livePasses;
        plan->finalImageContents = semantic.finalImageContents;
        std::vector<uint32_t> rasterDrawCounts;
        for (auto index : semantic.livePasses) {
            const auto &pass = data.passes[index];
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
            if (!std::holds_alternative<FrameRasterPass>(pass)) {
                if (auto error = LowerVulkanNonRasterPass(device, context, lease, resources, semantic.passResourceUses[index], index, pass,
                                                          encoder->steps))
                    return std::move(*error);
                continue;
            }

            const auto &raster         = std::get<FrameRasterPass>(pass);
            const auto  resolvedColors = ResolveColorAttachments(raster);
            if (const auto *error = std::get_if<FrameError>(&resolvedColors))
                return *error;
            const auto &colors   = std::get<ResolvedRasterColors>(resolvedColors);
            const bool  hasColor = colors.count > 0;
            const auto  refIdx   = hasColor ? colors.attachments[0].image.index : raster.depth->image.index;
            auto       *refImage = resources.images[refIdx];
            const auto &refDesc  = refImage->GetDescriptor();
            const auto  refView  = std::get<ResolvedRasterAttachmentView>(
                ResolveRasterAttachmentView(hasColor ? colors.attachments[0].view : raster.depth->view, refDesc));

            DynamicRasterStep step;
            step.extent     = {refView.extent.width, refView.extent.height};
            step.colorCount = colors.count;
            const auto readOnlyDepthPhysical =
                (raster.depth && raster.depth->readOnly) ? std::optional<uint32_t>{resources.bindings.imageBacking[raster.depth->image.index]}
                                                         : std::optional<uint32_t>{};
            if (auto error = resources.RasterInputs(semantic.passResourceUses[index], step.before, readOnlyDepthPhysical))
                return std::move(*error);

            VulkanRenderingInheritance inheritance{};
            inheritance.colorAttachmentCount = colors.count;
            inheritance.samples              = FromSampleCount(refDesc.samples);
            inheritance.depthFormat          = raster.depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;

            for (uint32_t i = 0; i < colors.count; ++i) {
                const auto &att   = colors.attachments[i];
                auto       *image = resources.images[att.image.index];
                const auto &desc  = image->GetDescriptor();
                if (!desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                const auto view = std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(att.view, desc));
                auto       vkView = resources.AttachmentView(att.image, att.view);
                if (auto *error = std::get_if<FrameError>(&vkView))
                    return std::move(*error);
                resources.ImageBarrier(att.image.index, ImageLayout::COLOR_ATTACHMENT, step.before, view.range);
                auto &info       = step.colors[i];
                info             = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                info.imageView   = std::get<VkImageView>(vkView);
                info.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                info.loadOp      = FromLoadOp(att.load);
                info.storeOp     = FromStoreOp(att.store);
                for (uint32_t c = 0; c < 4; ++c)
                    info.clearValue.color.float32[c] = att.clear.color.float32[c];
                inheritance.colorFormats[i] = image->GetVkFormat();

                if (att.resolve) {
                    const auto &resolve     = *att.resolve;
                    auto        resolveView = resources.AttachmentView(resolve.image, resolve.view);
                    if (auto *error = std::get_if<FrameError>(&resolveView))
                        return std::move(*error);
                    resources.ImageBarrier(resolve.image.index, ImageLayout::COLOR_ATTACHMENT, step.before,
                                           {resolve.view.mip, 1, resolve.view.layer, 1});
                    info.resolveMode        = VK_RESOLVE_MODE_AVERAGE_BIT;
                    info.resolveImageView   = std::get<VkImageView>(resolveView);
                    info.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                }
            }
            if (raster.depth) {
                auto *depth = resources.images[raster.depth->image.index];
                if (!depth->GetDescriptor().usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                auto depthView = resources.AttachmentView(raster.depth->image, raster.depth->view);
                if (auto *error = std::get_if<FrameError>(&depthView))
                    return std::move(*error);
                const ImageLayout   depthLayout   = raster.depth->readOnly ? ImageLayout::DEPTH_STENCIL_READ_ONLY : ImageLayout::DEPTH_STENCIL_ATTACHMENT;
                const VkImageLayout vkDepthLayout = raster.depth->readOnly ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                           : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                resources.ImageBarrier(raster.depth->image.index, depthLayout, step.before,
                                       {raster.depth->view.mip, 1, raster.depth->view.layer, 1});
                step.depth.imageView               = std::get<VkImageView>(depthView);
                step.depth.imageLayout             = vkDepthLayout;
                step.depth.loadOp                  = FromLoadOp(raster.depth->load);
                step.depth.storeOp =
                    (raster.depth->readOnly && device.HasStoreOpNone()) ? VK_ATTACHMENT_STORE_OP_NONE : FromStoreOp(raster.depth->store);
                step.depth.clearValue.depthStencil = {raster.depth->clear, 0};
                if (raster.depth->resolve) {
                    const auto &resolve      = *raster.depth->resolve;
                    auto        resolvedView = resources.AttachmentView(resolve.image, resolve.view);
                    if (auto *error = std::get_if<FrameError>(&resolvedView))
                        return std::move(*error);
                    resources.ImageBarrier(resolve.image.index, ImageLayout::DEPTH_STENCIL_ATTACHMENT, step.before,
                                           {resolve.view.mip, 1, resolve.view.layer, 1});
                    step.depth.resolveMode        = resolve.mode == DepthResolveMode::MINIMUM ? VK_RESOLVE_MODE_MIN_BIT : VK_RESOLVE_MODE_MAX_BIT;
                    step.depth.resolveImageView   = std::get<VkImageView>(resolvedView);
                    step.depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                }
            }
            auto draws = ResolveVulkanDraws(device, context, lease, resources, raster, colors, step.extent, nullptr);
            if (auto *error = std::get_if<FrameError>(&draws))
                return std::move(*error);
            step.draws = std::move(std::get<std::vector<VulkanDraw>>(draws));
            rasterDrawCounts.push_back(static_cast<uint32_t>(step.draws.size()));
            // Separate scopes keep intervening attachment hazards outside dynamic rendering.
            step.logicalPass = index;
            plan->rasterPasses.push_back({index, static_cast<uint32_t>(encoder->steps.size()), inheritance});
            encoder->steps.emplace_back(std::move(step));
        }
        const auto ranges = PlanVulkanDrawChunks(*plan, rasterDrawCounts, context.GetParallelWorkerCount(), context.GetMaxRecordings());
        for (size_t i = 0; i < plan->rasterPasses.size(); ++i)
            std::get<DynamicRasterStep>(encoder->steps[plan->rasterPasses[i].nativeScope]).fragments = ranges[i];
        resources.Finish(semantic, encoder->finalBarriers);
        uint32_t barriers = encoder->finalBarriers.Count();
        for (const auto &step : encoder->steps)
            barriers += std::visit([](const auto &s) { return s.before.Count(); }, step);
        encoder->totalBarrierCount = barriers;
        plan->resources            = std::move(resources.bindings);
        plan->graph     = std::move(graph);
        plan->encoder   = std::move(encoder);
        return plan;
    }
} // namespace sky::aurora
