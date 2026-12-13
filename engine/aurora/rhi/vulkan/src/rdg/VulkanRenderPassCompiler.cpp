#include "VulkanFrameCompiler.h"
#include "VulkanFramebufferCache.h"
#include "VulkanGraphResources.h"
#include "VulkanRenderPassCache.h"
#include <VulkanConversion.h>
#include <VulkanDevice.h>
#include <algorithm>
#include <rdg/VulkanDeviceFrameContext.h>

namespace sky::aurora {
    namespace {
        struct RenderPassClearSubresource {
            std::shared_ptr<VulkanCachedFramebuffer> framebuffer;
            VkExtent2D                               extent{};
            VkClearValue                             clear{};
        };
        struct RenderPassClearStep {
            uint32_t                                logicalPass = UINT32_MAX;
            VulkanBarriers                          before;
            std::vector<RenderPassClearSubresource> clears;
            void                                    Encode(const VulkanDeviceFunctions &fn, VkCommandBuffer command, VkQueryPool pool, uint32_t querySlot) const noexcept
            {
                before.Encode(fn, command);
                const bool profiled = pool && querySlot != UINT32_MAX;
                if (profiled)
                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot);
                for (const auto &sub : clears) {
                    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                    info.renderPass        = sub.framebuffer->renderPass->handle;
                    info.framebuffer       = sub.framebuffer->handle;
                    info.renderArea.extent = sub.extent;
                    info.clearValueCount   = 1;
                    info.pClearValues      = &sub.clear;
                    VkSubpassBeginInfo begin{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO};
                    begin.contents = VK_SUBPASS_CONTENTS_INLINE;
                    VkSubpassEndInfo end{VK_STRUCTURE_TYPE_SUBPASS_END_INFO};
                    fn.vkCmdBeginRenderPass2(command, &info, &begin);
                    fn.vkCmdEndRenderPass2(command, &end);
                }
                if (profiled)
                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot + 1);
            }
        };
        struct RenderPassStep {
            std::vector<uint32_t>                                      logicalPasses;
            VulkanBarriers                                             before;
            std::shared_ptr<VulkanCachedFramebuffer>                   framebuffer;
            VkExtent2D                                                 extent{};
            std::array<VkClearValue, MAX_VULKAN_RENDER_PASS_ATTACHMENTS> clear{};
            uint32_t                                                   attachmentCount = 0;
            std::vector<std::vector<VulkanDraw>>                       subpasses;
            std::vector<VulkanFragmentRange>                           fragments;
        };
        class VulkanRenderPassEncoder final : public VulkanFrameEncoder {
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
                    if (const auto *clear = std::get_if<RenderPassClearStep>(&step)) {
                        clear->Encode(fn, command, profilePool, QuerySlot(clear->logicalPass));
                        continue;
                    }
                    const auto &raster = std::get<RenderPassStep>(step);
                    raster.before.Encode(fn, command);
                    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                    info.renderPass        = raster.framebuffer->renderPass->handle;
                    info.framebuffer       = raster.framebuffer->handle;
                    info.renderArea.extent = raster.extent;
                    info.clearValueCount   = raster.attachmentCount;
                    info.pClearValues      = raster.clear.data();
                    VkSubpassBeginInfo begin{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO};
                    begin.contents = fragments.empty() || !raster.fragments.front().count ? VK_SUBPASS_CONTENTS_INLINE
                                                                                          : VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
                    fn.vkCmdBeginRenderPass2(command, &info, &begin);
                    VkSubpassEndInfo end{VK_STRUCTURE_TYPE_SUBPASS_END_INFO};
                    for (size_t subpass = 0; subpass < raster.subpasses.size(); ++subpass) {
                        const bool     inlineCommands = fragments.empty() || !raster.fragments[subpass].count;
                        const uint32_t querySlot      = QuerySlot(raster.logicalPasses[subpass]);
                        begin.contents                = inlineCommands ? VK_SUBPASS_CONTENTS_INLINE : VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
                        if (subpass)
                            fn.vkCmdNextSubpass2(command, &begin, &end);
                        if (profilePool && inlineCommands && querySlot != UINT32_MAX)
                            fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, querySlot);
                        if (inlineCommands)
                            EncodeVulkanDraws(fn, command, raster.extent, raster.subpasses[subpass]);
                        else
                            fn.vkCmdExecuteCommands(command, raster.fragments[subpass].count, fragments.data() + raster.fragments[subpass].first);
                        if (profilePool && inlineCommands && querySlot != UINT32_MAX)
                            fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, querySlot + 1);
                    }
                    fn.vkCmdEndRenderPass2(command, &end);
                }
                finalBarriers.Encode(fn, command);
            }
            void EncodeFragment(const VulkanDeviceFunctions &fn,
                                VkCommandBuffer              command,
                                const VulkanRasterPassPlan  &pass,
                                const VulkanEncodeTask      &task) const noexcept override
            {
                const auto    &raster    = std::get<RenderPassStep>(steps[pass.nativeScope]);
                const auto     subpass   = std::get<VulkanRenderPassInheritance>(pass.inheritance).subpass;
                const uint32_t querySlot = QuerySlot(pass.logicalPass);
                if (profilePool && querySlot != UINT32_MAX && task.firstDraw == 0)
                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, querySlot);
                EncodeVulkanDraws(fn, command, raster.extent,
                                  std::span<const VulkanDraw>(raster.subpasses[subpass]).subspan(task.firstDraw, task.drawCount));
                if (profilePool && querySlot != UINT32_MAX && task.firstDraw + task.drawCount == raster.subpasses[subpass].size())
                    fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profilePool, querySlot + 1);
            }
            std::vector<std::variant<VulkanTransferStep, RenderPassStep, VulkanComputeStep, VulkanCustomStep, RenderPassClearStep>> steps;
            VulkanBarriers                                                                                                          finalBarriers;
        };

        bool HasAnyColorResolve(const ResolvedRasterColors &colors) noexcept
        {
            for (uint32_t i = 0; i < colors.count; ++i)
                if (colors.attachments[i].resolve.has_value())
                    return true;
            return false;
        }
    } // namespace

    VulkanCompileResult VulkanRenderPassCompiler::Compile(std::shared_ptr<const FrozenFrameGraph> graph,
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
                return FrameError{FrameErrorCode::UNSUPPORTED, "RenderPass input attachment bindings are not implemented"};
        VulkanGraphResources resources(device, data, lease.context.deviceEpoch);
        if (auto error = resources.Resolve(semantic))
            return std::move(*error);
        auto encoder             = std::make_unique<VulkanRenderPassEncoder>();
        auto plan                = std::make_unique<VulkanCompiledFrame>();
        plan->livePasses         = semantic.livePasses;
        plan->finalImageContents = semantic.finalImageContents;
        std::vector<uint32_t> rasterDrawCounts;
        for (size_t cursor = 0; cursor < semantic.livePasses.size();) {
            const auto  index = semantic.livePasses[cursor++];
            const auto &pass  = data.passes[index];
            if (const auto *clear = std::get_if<ClearImagePass>(&pass)) {
                auto       *image   = resources.images[clear->image.index];
                const auto &desc    = image->GetDescriptor();
                const bool  isDepth = desc.format == PixelFormat::D32;
                RenderPassClearStep step;
                step.logicalPass = clear->profileLabel.empty() ? UINT32_MAX : index;
                resources.ActivateAliasedImage(clear->image.index, step.before);
                step.clears.reserve(static_cast<size_t>(clear->range.layers) * clear->range.levels);
                const ImageLayout   finalState  = isDepth ? ImageLayout::DEPTH_STENCIL_ATTACHMENT : ImageLayout::COLOR_ATTACHMENT;
                const VkImageLayout finalLayout = isDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                                          : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                for (uint32_t layer = clear->range.baseLayer; layer < clear->range.baseLayer + clear->range.layers; ++layer) {
                    for (uint32_t mip = clear->range.baseLevel; mip < clear->range.baseLevel + clear->range.levels; ++mip) {
                        VulkanImageViewKey viewKey{};
                        auto               vkView = resources.AttachmentView(clear->image, {mip, layer}, &viewKey);
                        if (auto *error = std::get_if<FrameError>(&vkView))
                            return std::move(*error);
                        const uint32_t subresource = layer * desc.mipLevels + mip;
                        VkAttachmentDescription2 attachment{VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2};
                        attachment.format         = image->GetVkFormat();
                        attachment.samples        = FromSampleCount(desc.samples);
                        attachment.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
                        attachment.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
                        attachment.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                        attachment.initialLayout  = FromImageLayout(resources.GetImageState(clear->image.index, subresource));
                        attachment.finalLayout    = finalLayout;

                        VkAttachmentReference2 ref{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
                        ref.attachment = 0;
                        ref.layout     = finalLayout;
                        ref.aspectMask = isDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

                        VkSubpassDescription2 subpass{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2};
                        subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
                        subpass.colorAttachmentCount    = isDepth ? 0 : 1;
                        subpass.pColorAttachments       = isDepth ? nullptr : &ref;
                        subpass.pDepthStencilAttachment = isDepth ? &ref : nullptr;

                        std::array<VkSubpassDependency2, 2> deps{{{VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2},
                                                                  {VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2}}};
                        const VkPipelineStageFlags stage =
                            isDepth ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
                                    : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                        const VkAccessFlags access =
                            isDepth ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)
                                    : (VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
                        deps[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
                        deps[0].dstSubpass    = 0;
                        deps[0].srcStageMask  = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                        deps[0].dstStageMask  = stage;
                        deps[0].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
                        deps[0].dstAccessMask = access;
                        deps[1].srcSubpass    = 0;
                        deps[1].dstSubpass    = VK_SUBPASS_EXTERNAL;
                        deps[1].srcStageMask  = stage;
                        deps[1].dstStageMask  = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                        deps[1].srcAccessMask = access;
                        deps[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

                        VkRenderPassCreateInfo2 create{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
                        create.attachmentCount = 1;
                        create.pAttachments    = &attachment;
                        create.subpassCount    = 1;
                        create.pSubpasses      = &subpass;
                        create.dependencyCount = static_cast<uint32_t>(deps.size());
                        create.pDependencies   = deps.data();
                        auto cachedPass        = device.GetRenderPassCache().Acquire(create, lease.context.deviceEpoch);
                        if (auto *error = std::get_if<FrameError>(&cachedPass))
                            return std::move(*error);

                        const VkExtent2D     extent{std::max(1u, desc.extent.width >> mip), std::max(1u, desc.extent.height >> mip)};
                        VulkanFramebufferKey fbKey{};
                        fbKey.epoch           = lease.context.deviceEpoch;
                        fbKey.width           = extent.width;
                        fbKey.height          = extent.height;
                        fbKey.layers          = 1;
                        fbKey.attachmentCount = 1;
                        fbKey.attachments[0]  = {image->GetId(), viewKey};
                        const VkImageView viewHandle = std::get<VkImageView>(vkView);
                        auto              cachedFb   = device.GetFramebufferCache().Acquire(
                            fbKey, std::move(std::get<std::shared_ptr<VulkanCachedRenderPass>>(cachedPass)), std::span{&viewHandle, 1});
                        if (auto *error = std::get_if<FrameError>(&cachedFb))
                            return std::move(*error);

                        RenderPassClearSubresource sub{};
                        sub.framebuffer = std::move(std::get<std::shared_ptr<VulkanCachedFramebuffer>>(cachedFb));
                        sub.extent      = extent;
                        if (isDepth) {
                            sub.clear.depthStencil = {clear->depth, 0};
                        } else {
                            for (uint32_t c = 0; c < 4; ++c)
                                sub.clear.color.float32[c] = clear->color.color.float32[c];
                        }
                        step.clears.push_back(std::move(sub));
                        resources.SetImageState(clear->image.index, subresource, finalState);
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
            const auto &colors       = std::get<ResolvedRasterColors>(resolvedColors);
            const bool  hasColor     = colors.count > 0;
            const bool  anyColorRes  = HasAnyColorResolve(colors);
            const auto  first        = cursor - 1;
            const auto *last         = &raster;
            auto        lastColors   = colors;
            // Only contiguous uses of identical attachment views (no resolves, same depth readOnly) can merge subpasses.
            while (cursor < semantic.livePasses.size()) {
                const auto *next = std::get_if<FrameRasterPass>(&data.passes[semantic.livePasses[cursor]]);
                if (!next || anyColorRes || (raster.depth && raster.depth->resolve) || (next->depth && next->depth->resolve))
                    break;
                const auto nextColorsRes = ResolveColorAttachments(*next);
                if (std::holds_alternative<FrameError>(nextColorsRes))
                    break;
                const auto &nextColors = std::get<ResolvedRasterColors>(nextColorsRes);
                if (HasAnyColorResolve(nextColors) || nextColors.count != colors.count)
                    break;
                bool colorMatch = true;
                for (uint32_t i = 0; i < colors.count; ++i) {
                    if (nextColors.attachments[i].image != colors.attachments[i].image ||
                        nextColors.attachments[i].view != colors.attachments[i].view || nextColors.attachments[i].load != LoadOp::LOAD ||
                        lastColors.attachments[i].store != StoreOp::STORE) {
                        colorMatch = false;
                        break;
                    }
                }
                if (!colorMatch)
                    break;
                if (next->depth.has_value() != raster.depth.has_value() ||
                    (next->depth && (next->depth->image != raster.depth->image || next->depth->view != raster.depth->view ||
                                     next->depth->readOnly != raster.depth->readOnly || next->depth->load != LoadOp::LOAD ||
                                     last->depth->store != StoreOp::STORE)))
                    break;
                last       = next;
                lastColors = nextColors;
                ++cursor;
            }
            const auto  subpassCount = static_cast<uint32_t>(cursor - first);
            const auto  refIdx       = hasColor ? colors.attachments[0].image.index : raster.depth->image.index;
            auto       *refImage     = resources.images[refIdx];
            const auto &refDesc      = refImage->GetDescriptor();
            const auto  refView      = std::get<ResolvedRasterAttachmentView>(
                ResolveRasterAttachmentView(hasColor ? colors.attachments[0].view : raster.depth->view, refDesc));

            RenderPassStep step;
            step.extent = {refView.extent.width, refView.extent.height};

            // Emit all sampled/buffer barriers before capturing attachment initialLayouts so co-sampled read-only depth stays consistent.
            const auto readOnlyDepthPhysical =
                (raster.depth && raster.depth->readOnly) ? std::optional<uint32_t>{resources.bindings.imageBacking[raster.depth->image.index]}
                                                         : std::optional<uint32_t>{};
            for (uint32_t i = 0; i < subpassCount; ++i) {
                const auto logical = semantic.livePasses[first + i];
                if (auto error = resources.RasterInputs(semantic.passResourceUses[logical], step.before, readOnlyDepthPhysical))
                    return std::move(*error);
            }

            std::array<VkAttachmentDescription2, MAX_VULKAN_RENDER_PASS_ATTACHMENTS> attachments{};
            for (auto &att : attachments)
                att.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
            std::array<VkImageView, MAX_VULKAN_RENDER_PASS_ATTACHMENTS> views{};
            VulkanFramebufferKey                                        fbKey{};
            fbKey.epoch  = lease.context.deviceEpoch;
            fbKey.width  = step.extent.width;
            fbKey.height = step.extent.height;
            fbKey.layers = 1;

            std::array<VkAttachmentReference2, MAX_COLOR_ATTACHMENTS> colorRefs{};
            std::array<VkAttachmentReference2, MAX_COLOR_ATTACHMENTS> resolveRefs{};
            std::array<uint32_t, MAX_COLOR_ATTACHMENTS>               colorSubresources{};
            std::array<uint32_t, MAX_COLOR_ATTACHMENTS>               resolveSubresources{};
            for (uint32_t i = 0; i < colors.count; ++i) {
                const auto &att   = colors.attachments[i];
                auto       *image = resources.images[att.image.index];
                const auto &desc  = image->GetDescriptor();
                if (!desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                const auto         view        = std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(att.view, desc));
                const uint32_t     attIndex    = step.attachmentCount++;
                VulkanImageViewKey viewKey{};
                auto               vkView = resources.AttachmentView(att.image, att.view, &viewKey);
                if (auto *error = std::get_if<FrameError>(&vkView))
                    return std::move(*error);
                colorSubresources[i]       = view.subresource;
                resources.ActivateAliasedImage(att.image.index, step.before);
                views[attIndex]            = std::get<VkImageView>(vkView);
                fbKey.attachments[attIndex] = {image->GetId(), viewKey};
                for (uint32_t c = 0; c < 4; ++c)
                    step.clear[attIndex].color.float32[c] = att.clear.color.float32[c];
                auto &description          = attachments[attIndex];
                description.format         = image->GetVkFormat();
                description.samples        = FromSampleCount(desc.samples);
                description.loadOp         = FromLoadOp(att.load);
                description.storeOp        = FromStoreOp(lastColors.attachments[i].store);
                description.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                description.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                description.initialLayout  = FromImageLayout(resources.GetImageState(att.image.index, view.subresource));
                description.finalLayout    = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

                colorRefs[i]            = {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
                colorRefs[i].attachment = attIndex;
                colorRefs[i].layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                colorRefs[i].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;

                resolveRefs[i]            = {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
                resolveRefs[i].attachment = VK_ATTACHMENT_UNUSED;
                resolveRefs[i].layout     = VK_IMAGE_LAYOUT_UNDEFINED;
            }

            VkAttachmentReference2 depthReference{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
            uint32_t               depthSubresource = 0;
            const bool             depthReadOnly    = raster.depth && raster.depth->readOnly;
            const VkImageLayout    vkDepthLayout    = depthReadOnly ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                    : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            if (raster.depth) {
                auto *depth = resources.images[raster.depth->image.index];
                if (!depth->GetDescriptor().usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                const auto         depthIndex = step.attachmentCount++;
                VulkanImageViewKey viewKey{};
                auto               depthView = resources.AttachmentView(raster.depth->image, raster.depth->view, &viewKey);
                if (auto *error = std::get_if<FrameError>(&depthView))
                    return std::move(*error);
                depthSubresource               = raster.depth->view.layer * depth->GetDescriptor().mipLevels + raster.depth->view.mip;
                resources.ActivateAliasedImage(raster.depth->image.index, step.before);
                views[depthIndex]              = std::get<VkImageView>(depthView);
                fbKey.attachments[depthIndex]  = {depth->GetId(), viewKey};
                step.clear[depthIndex].depthStencil = {raster.depth->clear, 0};
                auto &description              = attachments[depthIndex];
                description.format             = depth->GetVkFormat();
                description.samples            = FromSampleCount(depth->GetDescriptor().samples);
                description.loadOp             = FromLoadOp(raster.depth->load);
                description.storeOp =
                    (depthReadOnly && device.HasStoreOpNone()) ? VK_ATTACHMENT_STORE_OP_NONE : FromStoreOp(last->depth->store);
                description.stencilLoadOp      = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                description.stencilStoreOp     = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                description.initialLayout      = FromImageLayout(resources.GetImageState(raster.depth->image.index, depthSubresource));
                description.finalLayout        = vkDepthLayout;
                depthReference.attachment      = depthIndex;
                depthReference.layout          = vkDepthLayout;
                depthReference.aspectMask      = VK_IMAGE_ASPECT_DEPTH_BIT;
            }

            for (uint32_t i = 0; i < colors.count; ++i) {
                const auto &att = colors.attachments[i];
                if (!att.resolve)
                    continue;
                const auto        &resolve = *att.resolve;
                VulkanImageViewKey viewKey{};
                auto               resolvedView = resources.AttachmentView(resolve.image, resolve.view, &viewKey);
                if (auto *error = std::get_if<FrameError>(&resolvedView))
                    return std::move(*error);
                auto       *resolveImg       = resources.images[resolve.image.index];
                const auto &resolveDesc      = resolveImg->GetDescriptor();
                resolveSubresources[i]       = resolve.view.layer * resolveDesc.mipLevels + resolve.view.mip;
                resources.ActivateAliasedImage(resolve.image.index, step.before);
                const auto attachmentIndex   = step.attachmentCount++;
                views[attachmentIndex]       = std::get<VkImageView>(resolvedView);
                fbKey.attachments[attachmentIndex] = {resolveImg->GetId(), viewKey};
                auto &description            = attachments[attachmentIndex];
                description.format           = resolveImg->GetVkFormat();
                description.samples          = VK_SAMPLE_COUNT_1_BIT;
                description.loadOp           = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                description.storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
                description.stencilLoadOp    = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                description.stencilStoreOp   = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                description.initialLayout    = FromImageLayout(resources.GetImageState(resolve.image.index, resolveSubresources[i]));
                description.finalLayout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                resolveRefs[i].attachment    = attachmentIndex;
                resolveRefs[i].layout        = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                resolveRefs[i].aspectMask    = VK_IMAGE_ASPECT_COLOR_BIT;
            }

            VkAttachmentReference2                  depthResolveReference{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
            VkSubpassDescriptionDepthStencilResolve depthResolve{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE};
            uint32_t                                depthResolveSubresource = 0;
            if (raster.depth && raster.depth->resolve) {
                const auto        &resolve = *raster.depth->resolve;
                VulkanImageViewKey viewKey{};
                auto               resolvedView = resources.AttachmentView(resolve.image, resolve.view, &viewKey);
                if (auto *error = std::get_if<FrameError>(&resolvedView))
                    return std::move(*error);
                auto       *resolveImg           = resources.images[resolve.image.index];
                const auto &resolveDesc          = resolveImg->GetDescriptor();
                depthResolveSubresource          = resolve.view.layer * resolveDesc.mipLevels + resolve.view.mip;
                resources.ActivateAliasedImage(resolve.image.index, step.before);
                const auto attachmentIndex       = step.attachmentCount++;
                views[attachmentIndex]           = std::get<VkImageView>(resolvedView);
                fbKey.attachments[attachmentIndex] = {resolveImg->GetId(), viewKey};
                auto &description                = attachments[attachmentIndex];
                description.format               = VK_FORMAT_D32_SFLOAT;
                description.samples              = VK_SAMPLE_COUNT_1_BIT;
                description.loadOp               = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                description.storeOp              = VK_ATTACHMENT_STORE_OP_STORE;
                description.stencilLoadOp        = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                description.stencilStoreOp       = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                description.initialLayout        = FromImageLayout(resources.GetImageState(resolve.image.index, depthResolveSubresource));
                description.finalLayout          = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                depthResolveReference.attachment = attachmentIndex;
                depthResolveReference.layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                depthResolveReference.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                depthResolve.depthResolveMode    = resolve.mode == DepthResolveMode::MINIMUM ? VK_RESOLVE_MODE_MIN_BIT : VK_RESOLVE_MODE_MAX_BIT;
                depthResolve.pDepthStencilResolveAttachment = &depthResolveReference;
            }

            fbKey.attachmentCount = step.attachmentCount;

            std::vector<VkSubpassDescription2> subpasses(subpassCount, {VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2});
            for (auto &subpass : subpasses) {
                subpass.pNext                   = raster.depth && raster.depth->resolve ? &depthResolve : nullptr;
                subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
                subpass.colorAttachmentCount    = colors.count;
                subpass.pColorAttachments       = hasColor ? colorRefs.data() : nullptr;
                subpass.pResolveAttachments     = anyColorRes ? resolveRefs.data() : nullptr;
                subpass.pDepthStencilAttachment = raster.depth ? &depthReference : nullptr;
            }
            std::vector<VkSubpassDependency2> dependencies(subpassCount + 1, {VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2});
            dependencies[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
            dependencies[0].dstSubpass    = 0;
            dependencies[0].srcStageMask  = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            dependencies[0].dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dependencies[0].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            for (uint32_t i = 1; i < subpassCount; ++i) {
                auto &dependency        = dependencies[i];
                dependency.srcSubpass   = i - 1;
                dependency.dstSubpass   = i;
                dependency.srcStageMask = dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                dependency.srcAccessMask = dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                dependency.dependencyFlags                          = VK_DEPENDENCY_BY_REGION_BIT;
            }
            auto &outgoing         = dependencies.back();
            outgoing.srcSubpass    = subpassCount - 1;
            outgoing.dstSubpass    = VK_SUBPASS_EXTERNAL;
            outgoing.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            outgoing.dstStageMask  = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            outgoing.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            outgoing.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            if (raster.depth) {
                VkPipelineStageFlags stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
                VkAccessFlags        access = depthReadOnly
                                                  ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT)
                                                  : (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
                if (depthReadOnly)
                    stages |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
                for (auto &dependency : dependencies) {
                    if (dependency.srcSubpass != VK_SUBPASS_EXTERNAL) {
                        dependency.srcStageMask |= stages;
                        dependency.srcAccessMask |= access;
                    }
                    if (dependency.dstSubpass != VK_SUBPASS_EXTERNAL) {
                        dependency.dstStageMask |= stages;
                        dependency.dstAccessMask |= access;
                    }
                }
            }
            VkRenderPassCreateInfo2 create{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
            create.attachmentCount = step.attachmentCount;
            create.pAttachments    = attachments.data();
            create.subpassCount    = subpassCount;
            create.pSubpasses      = subpasses.data();
            create.dependencyCount = static_cast<uint32_t>(dependencies.size());
            create.pDependencies   = dependencies.data();
            auto cached            = device.GetRenderPassCache().Acquire(create, lease.context.deviceEpoch);
            if (auto *error = std::get_if<FrameError>(&cached))
                return std::move(*error);
            auto cachedPass = std::move(std::get<std::shared_ptr<VulkanCachedRenderPass>>(cached));
            auto cachedFb   = device.GetFramebufferCache().Acquire(fbKey, cachedPass, std::span{views.data(), step.attachmentCount});
            if (auto *error = std::get_if<FrameError>(&cachedFb))
                return std::move(*error);
            step.framebuffer = std::move(std::get<std::shared_ptr<VulkanCachedFramebuffer>>(cachedFb));

            for (uint32_t i = 0; i < subpassCount; ++i) {
                const auto  logical    = semantic.livePasses[first + i];
                SubpassInfo scope{step.framebuffer->renderPass->handle, i, step.framebuffer->renderPass->identity};
                const auto &rasterPass = std::get<FrameRasterPass>(data.passes[logical]);
                const auto  subColors  = std::get<ResolvedRasterColors>(ResolveColorAttachments(rasterPass));
                auto        draws      = ResolveVulkanDraws(device, context, lease, resources, rasterPass, subColors, step.extent, &scope);
                if (auto *error = std::get_if<FrameError>(&draws))
                    return std::move(*error);
                step.subpasses.push_back(std::move(std::get<std::vector<VulkanDraw>>(draws)));
                step.logicalPasses.push_back(logical);
                step.fragments.emplace_back();
                rasterDrawCounts.push_back(static_cast<uint32_t>(step.subpasses.back().size()));
                plan->rasterPasses.push_back({logical, static_cast<uint32_t>(encoder->steps.size()),
                                              VulkanRenderPassInheritance{scope.renderPass, step.framebuffer->handle, i}});
            }
            for (uint32_t i = 0; i < colors.count; ++i) {
                resources.SetImageState(colors.attachments[i].image.index, colorSubresources[i], ImageLayout::COLOR_ATTACHMENT);
                if (colors.attachments[i].resolve)
                    resources.SetImageState(colors.attachments[i].resolve->image.index, resolveSubresources[i], ImageLayout::COLOR_ATTACHMENT);
            }
            if (raster.depth)
                resources.SetImageState(raster.depth->image.index, depthSubresource,
                                        depthReadOnly ? ImageLayout::DEPTH_STENCIL_READ_ONLY : ImageLayout::DEPTH_STENCIL_ATTACHMENT);
            if (raster.depth && raster.depth->resolve)
                resources.SetImageState(raster.depth->resolve->image.index, depthResolveSubresource, ImageLayout::DEPTH_STENCIL_ATTACHMENT);
            encoder->steps.emplace_back(std::move(step));
        }
        const auto ranges = PlanVulkanDrawChunks(*plan, rasterDrawCounts, context.GetParallelWorkerCount(), context.GetMaxRecordings());
        for (size_t i = 0; i < plan->rasterPasses.size(); ++i) {
            auto      &step         = std::get<RenderPassStep>(encoder->steps[plan->rasterPasses[i].nativeScope]);
            const auto subpass      = std::get<VulkanRenderPassInheritance>(plan->rasterPasses[i].inheritance).subpass;
            step.fragments[subpass] = ranges[i];
        }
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
