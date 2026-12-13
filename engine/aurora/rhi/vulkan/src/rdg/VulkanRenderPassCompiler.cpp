#include "VulkanFrameCompiler.h"
#include "VulkanFramebufferCache.h"
#include "VulkanGraphResources.h"
#include "VulkanRenderPassCache.h"
#include <VulkanConversion.h>
#include <VulkanDevice.h>
#include <algorithm>
#include <common/RenderPassPlanner.h>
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
            void                                    Encode(const VulkanDeviceFunctions &fn,
                                                           VkCommandBuffer              command,
                                                           VkQueryPool                  pool,
                                                           uint32_t                     querySlot) const noexcept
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
            std::vector<uint32_t>                                        logicalPasses;
            VulkanBarriers                                               before;
            std::shared_ptr<VulkanCachedFramebuffer>                     framebuffer;
            VkExtent2D                                                   extent{};
            std::array<VkClearValue, MAX_VULKAN_RENDER_PASS_ATTACHMENTS> clear{};
            uint32_t                                                     attachmentCount = 0;
            std::vector<std::vector<VulkanDraw>>                         subpasses;
            std::vector<VulkanFragmentRange>                             fragments;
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

        void ExternalSrcFromLayout(VkImageLayout layout, VkPipelineStageFlags &stage, VkAccessFlags &access) noexcept
        {
            switch (layout) {
            case VK_IMAGE_LAYOUT_UNDEFINED:
                stage |= VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                break;
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
                stage |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                access |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                break;
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
                stage |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                access |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                break;
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
                stage |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
                break;
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
                stage |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
                break;
            case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
                stage |= VK_PIPELINE_STAGE_TRANSFER_BIT;
                access |= VK_ACCESS_TRANSFER_WRITE_BIT;
                break;
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
                stage |= VK_PIPELINE_STAGE_TRANSFER_BIT;
                break;
            case VK_IMAGE_LAYOUT_GENERAL:
                stage |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                access |= VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                break;
            default:
                stage |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
                access |= VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
                break;
            }
        }

        constexpr VkPipelineStageFlags kExternalConsumerStages =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr VkAccessFlags kExternalConsumerAccess =
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;

        void MergeDependency(std::vector<VkSubpassDependency2> &deps, const VkSubpassDependency2 &entry)
        {
            for (auto &existing : deps) {
                if (existing.srcSubpass == entry.srcSubpass && existing.dstSubpass == entry.dstSubpass &&
                    existing.dependencyFlags == entry.dependencyFlags) {
                    existing.srcStageMask |= entry.srcStageMask;
                    existing.dstStageMask |= entry.dstStageMask;
                    existing.srcAccessMask |= entry.srcAccessMask;
                    existing.dstAccessMask |= entry.dstAccessMask;
                    return;
                }
            }
            deps.push_back(entry);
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

        const auto           &caps = device.GetCapability();
        RenderPassMergePolicy rp2Policy{};
        rp2Policy.allowPassClustering             = true;
        rp2Policy.allowSubpassMerge               = true;
        rp2Policy.allowInputAttachments           = caps.supportsTileLocalRead;
        rp2Policy.allowDepthInputAttachment       = caps.supportsDepthTileLocalRead;
        rp2Policy.allowIndependentOutputRemapping = !caps.tileLocalReadRequiresAlignedSlots;
        rp2Policy.allowSparseColorSlots           = true;
        rp2Policy.allowTailResolveMerge           = true;
        rp2Policy.supportsMemoryless              = caps.supportsMemoryless;
        rp2Policy.elideDeadTransientStores        = true;
        rp2Policy.maxColorAttachments             = MAX_COLOR_ATTACHMENTS;
        rp2Policy.maxTotalAttachments             = MAX_VULKAN_RENDER_PASS_ATTACHMENTS;
        rp2Policy.maxTileColorBytesPerPixel       = caps.maxTileColorBytesPerPixel;
        auto planned = PlanRenderPasses(data, semantic, rp2Policy);
        if (auto *error = std::get_if<FrameError>(&planned))
            return std::move(*error);
        const auto &rpPlan = std::get<RenderPassPlan>(planned);

        FrameTransientAcquireHints hints{rpPlan.scheduledBufferLifetimes, rpPlan.scheduledImageLifetimes, rpPlan.memorylessImages,
                                         rpPlan.transientInputAttachmentImages};
        VulkanGraphResources       resources(device, data, lease.context.deviceEpoch);
        if (auto error = resources.Resolve(semantic, &hints))
            return std::move(*error);

        auto encoder               = std::make_unique<VulkanRenderPassEncoder>();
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
                    RenderPassClearStep step;
                    step.logicalPass = clear->profileLabel.empty() ? UINT32_MAX : index;
                    resources.ActivateAliasedImage(clear->image.index, step.before);
                    step.clears.reserve(static_cast<size_t>(clear->range.layers) * clear->range.levels);
                    const VkImageLayout finalLayout =
                        isDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    for (uint32_t layer = clear->range.baseLayer; layer < clear->range.baseLayer + clear->range.layers; ++layer) {
                        for (uint32_t mip = clear->range.baseLevel; mip < clear->range.baseLevel + clear->range.levels; ++mip) {
                            VulkanImageViewKey viewKey{};
                            auto               vkView = resources.AttachmentView(clear->image, {mip, layer}, &viewKey);
                            if (auto *error = std::get_if<FrameError>(&vkView))
                                return std::move(*error);
                            const uint32_t            subresource = layer * desc.mipLevels + mip;
                            const VkImageLayout       initial     = resources.GetImageState(clear->image.index, subresource);
                            VkAttachmentDescription2  attachment{VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2};
                            attachment.format         = image->GetVkFormat();
                            attachment.samples        = FromSampleCount(desc.samples);
                            attachment.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
                            attachment.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
                            attachment.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                            attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                            attachment.initialLayout  = initial;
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
                            VkPipelineStageFlags extSrcStage  = 0;
                            VkAccessFlags        extSrcAccess = 0;
                            ExternalSrcFromLayout(initial, extSrcStage, extSrcAccess);
                            deps[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
                            deps[0].dstSubpass    = 0;
                            deps[0].srcStageMask  = extSrcStage;
                            deps[0].dstStageMask  = stage;
                            deps[0].srcAccessMask = extSrcAccess;
                            deps[0].dstAccessMask = access;
                            deps[1].srcSubpass    = 0;
                            deps[1].dstSubpass    = VK_SUBPASS_EXTERNAL;
                            deps[1].srcStageMask  = stage;
                            deps[1].dstStageMask  = kExternalConsumerStages;
                            deps[1].srcAccessMask = access;
                            deps[1].dstAccessMask = kExternalConsumerAccess;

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
                            resources.SetImageState(clear->image.index, subresource, finalLayout);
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

            const auto    &rp              = rpPlan.renderPasses[plannedStep.index];
            const uint32_t subpassCount    = static_cast<uint32_t>(rp.subpasses.size());
            const uint32_t attachmentCount = static_cast<uint32_t>(rp.attachments.size());

            RenderPassStep step;
            step.extent          = {rp.extent.width, rp.extent.height};
            step.attachmentCount = attachmentCount;

            // Identify co-sampled read-only depth (if readOnly across the entire merged RenderPass).
            std::optional<uint32_t> readOnlyDepthPhysical;
            for (const auto &pa : rp.attachments) {
                if (pa.isDepth && !pa.isResolve && pa.isReadOnly) {
                    readOnlyDepthPhysical = resources.bindings.imageBacking[pa.image.index];
                    break;
                }
            }
            for (const auto &sub : rp.subpasses) {
                if (auto error = resources.RasterInputs(semantic.passResourceUses[sub.logicalPass], step.before, readOnlyDepthPhysical))
                    return std::move(*error);
            }

            std::vector<uint8_t> writtenAsColor(attachmentCount, 0u);
            for (const auto &sub : rp.subpasses)
                for (const uint32_t cIdx : sub.colorAttachments)
                    if (cIdx != UINT32_MAX)
                        writtenAsColor[cIdx] = 1u;

            std::array<VkAttachmentDescription2, MAX_VULKAN_RENDER_PASS_ATTACHMENTS> attachments{};
            for (auto &att : attachments)
                att.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
            std::array<VkImageView, MAX_VULKAN_RENDER_PASS_ATTACHMENTS> views{};
            VulkanFramebufferKey                                        fbKey{};
            fbKey.epoch           = lease.context.deviceEpoch;
            fbKey.width           = step.extent.width;
            fbKey.height          = step.extent.height;
            fbKey.layers          = 1;
            fbKey.attachmentCount = attachmentCount;

            for (uint32_t a = 0; a < attachmentCount; ++a) {
                const auto &pa    = rp.attachments[a];
                auto       *image = resources.images[pa.image.index];
                const auto &desc  = image->GetDescriptor();
                if (writtenAsColor[a] && !desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Color attachment lacks RENDER_TARGET usage"};
                if (pa.isDepth && !pa.isResolve && !desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Depth attachment lacks DEPTH_STENCIL usage"};
                if (pa.usedAsInput && !desc.usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Input attachment lacks INPUT_ATTACHMENT usage"};

                VulkanImageViewKey viewKey{};
                auto               vkView = resources.AttachmentView(pa.image, pa.view, &viewKey);
                if (auto *error = std::get_if<FrameError>(&vkView))
                    return std::move(*error);
                resources.ActivateAliasedImage(pa.image.index, step.before);
                views[a]             = std::get<VkImageView>(vkView);
                fbKey.attachments[a] = {image->GetId(), viewKey};
                if (pa.isDepth) {
                    step.clear[a].depthStencil = {pa.depthClear, 0};
                } else {
                    for (uint32_t c = 0; c < 4; ++c)
                        step.clear[a].color.float32[c] = pa.clear.color.float32[c];
                }
                auto &description          = attachments[a];
                description.format         = image->GetVkFormat();
                description.samples        = FromSampleCount(desc.samples);
                description.loadOp         = FromLoadOp(pa.load);
                description.storeOp        = (pa.isDepth && !pa.isResolve && pa.isReadOnly && device.HasStoreOpNone())
                                                 ? VK_ATTACHMENT_STORE_OP_NONE
                                                 : FromStoreOp(pa.store);
                description.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                description.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                description.initialLayout  = resources.GetImageState(pa.image.index, pa.subresource);
                description.finalLayout    = pa.isDepth ? (pa.isReadOnly ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                         : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
                                                        : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }

            std::vector<VkSubpassDescription2>                         subpasses(subpassCount, {VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2});
            std::vector<std::vector<VkAttachmentReference2>>           subColorRefs(subpassCount);
            std::vector<std::vector<VkAttachmentReference2>>           subResolveRefs(subpassCount);
            std::vector<std::vector<VkAttachmentReference2>>           subInputRefs(subpassCount);
            std::vector<VkAttachmentReference2>                        subDepthRefs(subpassCount, {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2});
            std::vector<VkAttachmentReference2>                        subDepthResolveRefs(subpassCount, {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2});
            std::vector<VkSubpassDescriptionDepthStencilResolve>       subDepthResolveExts(
                subpassCount, {VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE});
            std::vector<VulkanInputAttachmentContext>                  subInputContexts(subpassCount);
            std::vector<uint32_t>                                      firstUserSubpass(attachmentCount, UINT32_MAX);
            std::vector<uint32_t>                                      lastWriterSubpass(attachmentCount, UINT32_MAX);
            std::vector<VkPipelineStageFlags>                          subSrcStages(subpassCount, 0);
            std::vector<VkAccessFlags>                                 subSrcAccess(subpassCount, 0);
            std::vector<VkPipelineStageFlags>                          subDstStages(subpassCount, 0);
            std::vector<VkAccessFlags>                                 subDstAccess(subpassCount, 0);
            std::vector<VkSubpassDependency2>                          extraDependencies;

            for (uint32_t s = 0; s < subpassCount; ++s) {
                const auto &sub = rp.subpasses[s];
                std::vector<uint8_t> isColorInSub(attachmentCount, 0u);
                std::vector<uint8_t> isInputInSub(attachmentCount, 0u);
                for (const uint32_t cIdx : sub.colorAttachments)
                    if (cIdx != UINT32_MAX)
                        isColorInSub[cIdx] = 1u;
                for (const uint32_t inIdx : sub.inputAttachments)
                    if (inIdx != UINT32_MAX)
                        isInputInSub[inIdx] = 1u;

                auto recordUse = [&](uint32_t attIdx, VkPipelineStageFlags dstStage, VkAccessFlags dstAcc, bool writes,
                                     VkPipelineStageFlags srcStage, VkAccessFlags srcAcc) {
                    if (firstUserSubpass[attIdx] == UINT32_MAX)
                        firstUserSubpass[attIdx] = s;
                    subDstStages[s] |= dstStage;
                    subDstAccess[s] |= dstAcc;
                    if (lastWriterSubpass[attIdx] != UINT32_MAX && lastWriterSubpass[attIdx] + 1 < s) {
                        VkSubpassDependency2 dep{VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2};
                        dep.srcSubpass      = lastWriterSubpass[attIdx];
                        dep.dstSubpass      = s;
                        dep.srcStageMask    = rp.attachments[attIdx].isDepth
                                                  ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
                                                  : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                        dep.srcAccessMask   = rp.attachments[attIdx].isDepth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                                                             : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                        dep.dstStageMask    = dstStage;
                        dep.dstAccessMask   = dstAcc;
                        dep.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
                        MergeDependency(extraDependencies, dep);
                    }
                    if (writes) {
                        subSrcStages[s] |= srcStage;
                        subSrcAccess[s] |= srcAcc;
                        lastWriterSubpass[attIdx] = s;
                    }
                };

                bool hasColorResolve = false;
                for (const uint32_t r : sub.colorResolveAttachments)
                    if (r != UINT32_MAX)
                        hasColorResolve = true;

                subColorRefs[s].resize(sub.colorAttachments.size(), {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2});
                if (hasColorResolve)
                    subResolveRefs[s].resize(sub.colorAttachments.size(), {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2});
                for (size_t i = 0; i < sub.colorAttachments.size(); ++i) {
                    const uint32_t attIdx = sub.colorAttachments[i];
                    if (attIdx == UINT32_MAX) {
                        subColorRefs[s][i].attachment = VK_ATTACHMENT_UNUSED;
                        subColorRefs[s][i].layout     = VK_IMAGE_LAYOUT_UNDEFINED;
                        if (hasColorResolve) {
                            subResolveRefs[s][i].attachment = VK_ATTACHMENT_UNUSED;
                            subResolveRefs[s][i].layout     = VK_IMAGE_LAYOUT_UNDEFINED;
                        }
                        continue;
                    }
                    const bool          selfRm = isInputInSub[attIdx] != 0u;
                    const VkImageLayout layout = selfRm ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    subColorRefs[s][i].attachment = attIdx;
                    subColorRefs[s][i].layout     = layout;
                    subColorRefs[s][i].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    attachments[attIdx].finalLayout = layout;
                    if (selfRm && subInputContexts[s].generalCount < MAX_COLOR_ATTACHMENTS) {
                        const uint32_t phys = resources.bindings.imageBacking[rp.attachments[attIdx].image.index];
                        if (!subInputContexts[s].HasGeneral(phys))
                            subInputContexts[s].generalPhysicalImages[subInputContexts[s].generalCount++] = phys;
                    }
                    recordUse(attIdx, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, true,
                              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

                    if (hasColorResolve) {
                        const uint32_t rIdx = sub.colorResolveAttachments[i];
                        if (rIdx != UINT32_MAX) {
                            subResolveRefs[s][i].attachment = rIdx;
                            subResolveRefs[s][i].layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                            subResolveRefs[s][i].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                            attachments[rIdx].finalLayout   = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                            recordUse(rIdx, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, true,
                                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
                        } else {
                            subResolveRefs[s][i].attachment = VK_ATTACHMENT_UNUSED;
                            subResolveRefs[s][i].layout     = VK_IMAGE_LAYOUT_UNDEFINED;
                        }
                    }
                }

                subInputRefs[s].resize(sub.inputAttachments.size(), {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2});
                for (size_t slot = 0; slot < sub.inputAttachments.size(); ++slot) {
                    const uint32_t attIdx = sub.inputAttachments[slot];
                    if (attIdx == UINT32_MAX) {
                        subInputRefs[s][slot].attachment = VK_ATTACHMENT_UNUSED;
                        subInputRefs[s][slot].layout     = VK_IMAGE_LAYOUT_UNDEFINED;
                        continue;
                    }
                    const bool          isDepthAtt = rp.attachments[attIdx].isDepth;
                    const bool          selfRm     = !isDepthAtt && isColorInSub[attIdx] != 0u;
                    const VkImageLayout layout     = isDepthAtt ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                : (selfRm ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    subInputRefs[s][slot].attachment = attIdx;
                    subInputRefs[s][slot].layout     = layout;
                    subInputRefs[s][slot].aspectMask = isDepthAtt ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
                    attachments[attIdx].finalLayout  = layout;
                    recordUse(attIdx, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT, false, 0, 0);
                }

                if (sub.depthAttachment != UINT32_MAX) {
                    const uint32_t      dIdx   = sub.depthAttachment;
                    const VkImageLayout layout = sub.depthReadOnly ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                   : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                    subDepthRefs[s].attachment    = dIdx;
                    subDepthRefs[s].layout        = layout;
                    subDepthRefs[s].aspectMask    = VK_IMAGE_ASPECT_DEPTH_BIT;
                    attachments[dIdx].finalLayout = layout;
                    VkPipelineStageFlags dStages  = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
                    VkAccessFlags        dAccess  = sub.depthReadOnly
                                                        ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT)
                                                        : (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
                    if (sub.depthReadOnly)
                        dStages |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
                    recordUse(dIdx, dStages, dAccess, !sub.depthReadOnly, dStages,
                              sub.depthReadOnly ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                                                : (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT));
                }

                if (sub.depthResolveAttachment != UINT32_MAX) {
                    const uint32_t drIdx = sub.depthResolveAttachment;
                    subDepthResolveRefs[s].attachment = drIdx;
                    subDepthResolveRefs[s].layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                    subDepthResolveRefs[s].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                    attachments[drIdx].finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                    subDepthResolveExts[s].depthResolveMode =
                        rp.attachments[drIdx].depthResolveMode == DepthResolveMode::MINIMUM ? VK_RESOLVE_MODE_MIN_BIT : VK_RESOLVE_MODE_MAX_BIT;
                    subDepthResolveExts[s].pDepthStencilResolveAttachment = &subDepthResolveRefs[s];
                    subpasses[s].pNext                                    = &subDepthResolveExts[s];
                    recordUse(drIdx, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, true,
                              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
                }

                auto &sp                   = subpasses[s];
                sp.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
                sp.inputAttachmentCount    = static_cast<uint32_t>(subInputRefs[s].size());
                sp.pInputAttachments       = subInputRefs[s].empty() ? nullptr : subInputRefs[s].data();
                sp.colorAttachmentCount    = static_cast<uint32_t>(subColorRefs[s].size());
                sp.pColorAttachments       = subColorRefs[s].empty() ? nullptr : subColorRefs[s].data();
                sp.pResolveAttachments     = hasColorResolve ? subResolveRefs[s].data() : nullptr;
                sp.pDepthStencilAttachment = sub.depthAttachment != UINT32_MAX ? &subDepthRefs[s] : nullptr;
                sp.preserveAttachmentCount = static_cast<uint32_t>(sub.preserveAttachments.size());
                sp.pPreserveAttachments    = sub.preserveAttachments.empty() ? nullptr : sub.preserveAttachments.data();

                if (sub.hasColorLocalRead) {
                    VkSubpassDependency2 selfDep{VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2};
                    selfDep.srcSubpass      = s;
                    selfDep.dstSubpass      = s;
                    selfDep.srcStageMask    = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                    selfDep.dstStageMask    = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                    selfDep.srcAccessMask   = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                    selfDep.dstAccessMask   = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                    selfDep.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
                    MergeDependency(extraDependencies, selfDep);
                }
            }

            // Core dependency chain: [0] EXTERNAL->0, [1..S-1] (s-1)->s BY_REGION, [S] (S-1)->EXTERNAL,
            // followed by extra deps for attachments introduced after subpass 0, preserved jumps, or self-RMW.
            std::vector<VkSubpassDependency2> dependencies(subpassCount + 1, {VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2});
            {
                VkPipelineStageFlags extSrcStage  = 0;
                VkAccessFlags        extSrcAccess = 0;
                for (uint32_t a = 0; a < attachmentCount; ++a) {
                    if (firstUserSubpass[a] == 0)
                        ExternalSrcFromLayout(attachments[a].initialLayout, extSrcStage, extSrcAccess);
                }
                if (!extSrcStage)
                    extSrcStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                dependencies[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
                dependencies[0].dstSubpass    = 0;
                dependencies[0].srcStageMask  = extSrcStage;
                dependencies[0].srcAccessMask = extSrcAccess;
                dependencies[0].dstStageMask  = subDstStages[0] ? subDstStages[0] : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                dependencies[0].dstAccessMask = subDstAccess[0];
            }
            for (uint32_t s = 1; s < subpassCount; ++s) {
                auto &dep           = dependencies[s];
                dep.srcSubpass      = s - 1;
                dep.dstSubpass      = s;
                dep.srcStageMask    = subSrcStages[s - 1] ? subSrcStages[s - 1] : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                dep.srcAccessMask   = subSrcAccess[s - 1];
                dep.dstStageMask    = subDstStages[s] ? subDstStages[s] : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                dep.dstAccessMask   = subDstAccess[s];
                dep.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
            }
            {
                VkPipelineStageFlags outSrcStage  = subSrcStages[subpassCount - 1];
                VkAccessFlags        outSrcAccess = subSrcAccess[subpassCount - 1];
                if (!outSrcStage)
                    outSrcStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                auto &outgoing         = dependencies[subpassCount];
                outgoing.srcSubpass    = subpassCount - 1;
                outgoing.dstSubpass    = VK_SUBPASS_EXTERNAL;
                outgoing.srcStageMask  = outSrcStage;
                outgoing.srcAccessMask = outSrcAccess;
                outgoing.dstStageMask  = kExternalConsumerStages;
                outgoing.dstAccessMask = kExternalConsumerAccess;
            }
            for (uint32_t a = 0; a < attachmentCount; ++a) {
                if (firstUserSubpass[a] > 0 && firstUserSubpass[a] < subpassCount) {
                    const uint32_t       s            = firstUserSubpass[a];
                    VkPipelineStageFlags extSrcStage  = 0;
                    VkAccessFlags        extSrcAccess = 0;
                    ExternalSrcFromLayout(attachments[a].initialLayout, extSrcStage, extSrcAccess);
                    VkSubpassDependency2 dep{VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2};
                    dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
                    dep.dstSubpass    = s;
                    dep.srcStageMask  = extSrcStage ? extSrcStage : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                    dep.srcAccessMask = extSrcAccess;
                    dep.dstStageMask  = subDstStages[s] ? subDstStages[s] : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                    dep.dstAccessMask = subDstAccess[s];
                    MergeDependency(extraDependencies, dep);
                }
                if (lastWriterSubpass[a] != UINT32_MAX && lastWriterSubpass[a] + 1 < subpassCount &&
                    attachments[a].storeOp == VK_ATTACHMENT_STORE_OP_STORE) {
                    const uint32_t       w = lastWriterSubpass[a];
                    VkSubpassDependency2 dep{VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2};
                    dep.srcSubpass    = w;
                    dep.dstSubpass    = VK_SUBPASS_EXTERNAL;
                    dep.srcStageMask  = subSrcStages[w] ? subSrcStages[w] : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                    dep.srcAccessMask = subSrcAccess[w];
                    dep.dstStageMask  = kExternalConsumerStages;
                    dep.dstAccessMask = kExternalConsumerAccess;
                    MergeDependency(extraDependencies, dep);
                }
            }
            for (const auto &extra : extraDependencies)
                dependencies.push_back(extra);

            VkRenderPassCreateInfo2 create{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
            create.attachmentCount = attachmentCount;
            create.pAttachments    = attachments.data();
            create.subpassCount    = subpassCount;
            create.pSubpasses      = subpasses.data();
            create.dependencyCount = static_cast<uint32_t>(dependencies.size());
            create.pDependencies   = dependencies.data();
            auto cached            = device.GetRenderPassCache().Acquire(create, lease.context.deviceEpoch);
            if (auto *error = std::get_if<FrameError>(&cached))
                return std::move(*error);
            auto cachedPass = std::move(std::get<std::shared_ptr<VulkanCachedRenderPass>>(cached));
            auto cachedFb   = device.GetFramebufferCache().Acquire(fbKey, cachedPass, std::span{views.data(), attachmentCount});
            if (auto *error = std::get_if<FrameError>(&cachedFb))
                return std::move(*error);
            step.framebuffer = std::move(std::get<std::shared_ptr<VulkanCachedFramebuffer>>(cachedFb));

            for (uint32_t s = 0; s < subpassCount; ++s) {
                const uint32_t logical    = rp.subpasses[s].logicalPass;
                SubpassInfo    scope{step.framebuffer->renderPass->handle, s, step.framebuffer->renderPass->identity};
                const auto    &rasterPass = std::get<FrameRasterPass>(data.passes[logical]);
                const auto     subColors  = std::get<ResolvedRasterColors>(ResolveColorAttachments(rasterPass));
                auto           draws =
                    ResolveVulkanDraws(device, context, lease, resources, rasterPass, subColors, step.extent, &scope, nullptr, &subInputContexts[s]);
                if (auto *error = std::get_if<FrameError>(&draws))
                    return std::move(*error);
                step.subpasses.push_back(std::move(std::get<std::vector<VulkanDraw>>(draws)));
                step.logicalPasses.push_back(logical);
                step.fragments.emplace_back();
                rasterDrawCounts.push_back(static_cast<uint32_t>(step.subpasses.back().size()));
                plan->rasterPasses.push_back({logical, static_cast<uint32_t>(encoder->steps.size()),
                                              VulkanRenderPassInheritance{scope.renderPass, step.framebuffer->handle, s}});
            }
            for (uint32_t a = 0; a < attachmentCount; ++a)
                resources.SetImageState(rp.attachments[a].image.index, rp.attachments[a].subresource, attachments[a].finalLayout);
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
        plan->graph                = std::move(graph);
        plan->encoder              = std::move(encoder);
        return plan;
    }
} // namespace sky::aurora
