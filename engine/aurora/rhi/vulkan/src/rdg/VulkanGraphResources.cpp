#include "VulkanGraphResources.h"

#include <aurora/rdg/FrameBindings.h>

#include <VulkanConversion.h>
#include <VulkanDevice.h>
#include <VulkanInstance.h>
#include <VulkanSampler.h>
#include <VulkanShader.h>
#include <algorithm>
#include <array>
#include <core/profile/Profiler.h>
#include <cstring>
#include <map>
#include <rdg/VulkanDeviceFrameContext.h>

namespace sky::aurora {
    static_assert(sizeof(CmdDrawLinear) == sizeof(VkDrawIndirectCommand));
    static_assert(sizeof(CmdDrawIndexed) == sizeof(VkDrawIndexedIndirectCommand));
    static_assert(sizeof(CmdDispatch) == sizeof(VkDispatchIndirectCommand));
    namespace {
        VulkanResourceAccess BufferAccess(CopyBufferState state)
        {
            switch (state) {
            case CopyBufferState::HOST_WRITE: return {VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT};
            case CopyBufferState::HOST_READ: return {VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
            case CopyBufferState::COPY_SOURCE: return {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
            case CopyBufferState::COPY_DESTINATION: return {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
            case CopyBufferState::RASTER_READ:
                return {VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT |
                            VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
            case CopyBufferState::SHADER_READ:
                return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
            case CopyBufferState::UNORDERED_ACCESS:
                // Custom may use storage from graphics; the state must cover both sides of that pass.
                return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
            default: return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
            }
        }
        VulkanResourceAccess ImageAccess(VkImageLayout state)
        {
            switch (state) {
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
                return {VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                        VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT};
            case VK_IMAGE_LAYOUT_GENERAL:
                return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                                                                  VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                                                  VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT};
            case VK_IMAGE_LAYOUT_UNDEFINED: return {VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
                return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
            case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
                // The same layout can contain fixed-function depth resolve writes at COLOR_ATTACHMENT_OUTPUT.
                return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
                return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                            VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT |
                            VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT};
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
            case VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR:
                return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                            VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT};
#endif
            default: return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
            }
        }
        bool ImageBoundary(ImageLayout state)
        {
            return state == ImageLayout::SHADER_READ_ONLY || state == ImageLayout::UNDEFINED || state == ImageLayout::GENERAL ||
                   state == ImageLayout::COLOR_ATTACHMENT || state == ImageLayout::TRANSFER_SRC || state == ImageLayout::TRANSFER_DST ||
                   state == ImageLayout::DEPTH_STENCIL_ATTACHMENT || state == ImageLayout::DEPTH_STENCIL_READ_ONLY || state == ImageLayout::PRESENT;
        }
    } // namespace
    FrameError VulkanFrameError(VkResult error, FrameErrorCode phase) noexcept
    {
        const auto code = error == VK_ERROR_DEVICE_LOST                                                    ? GpuErrorCode::DEVICE_LOST
                          : error == VK_ERROR_OUT_OF_HOST_MEMORY || error == VK_ERROR_OUT_OF_DEVICE_MEMORY ? GpuErrorCode::OUT_OF_MEMORY
                                                                                                           : GpuErrorCode::NATIVE_ERROR;
        return {phase, {}, {code, error}};
    }
    void VulkanBarriers::Encode(const VulkanDeviceFunctions &fn, VkCommandBuffer command) const noexcept
    {
        if (memory.empty() && buffers.empty() && images.empty())
            return;
        VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        info.memoryBarrierCount       = static_cast<uint32_t>(memory.size());
        info.pMemoryBarriers          = memory.data();
        info.bufferMemoryBarrierCount = static_cast<uint32_t>(buffers.size());
        info.pBufferMemoryBarriers    = buffers.data();
        info.imageMemoryBarrierCount  = static_cast<uint32_t>(images.size());
        info.pImageMemoryBarriers     = images.data();
        fn.vkCmdPipelineBarrier2(command, &info);
    }
    void VulkanTransferStep::Encode(const VulkanDeviceFunctions &fn, VkCommandBuffer command, VkQueryPool pool, uint32_t querySlot) const noexcept
    {
        before.Encode(fn, command);
        const bool profiled = pool && querySlot != UINT32_MAX;
        if (profiled)
            fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot);
        if (!image)
            fn.vkCmdCopyBuffer(command, source, destination, 1, &bufferRegion);
        else if (source)
            fn.vkCmdCopyBufferToImage(command, source, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &imageRegion);
        else
            fn.vkCmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination, 1, &imageRegion);
        if (profiled)
            fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot + 1);
    }
    std::optional<FrameError> VulkanGraphResources::Resolve(const FrameGraphAnalysis &analysis, const FrameTransientAcquireHints *hints)
    {
        if (auto error = ValidateFrameFormatFeatures(data, analysis, [&](PixelFormat format) { return device.GetFormatFeatureFlags(format); }))
            return error;
        for (auto index : analysis.livePasses) {
            const auto *raster = std::get_if<FrameRasterPass>(&data.passes[index]);
            if (!raster || !raster->depth || !raster->depth->resolve)
                continue;
            const auto supportedModes = device.GetSupportedDepthResolveModes();
            const auto mode           = raster->depth->resolve->mode == DepthResolveMode::MINIMUM ? VK_RESOLVE_MODE_MIN_BIT : VK_RESOLVE_MODE_MAX_BIT;
            if (!(supportedModes & mode))
                return FrameError{FrameErrorCode::UNSUPPORTED, "Depth resolve mode is unavailable"};
        }
        for (auto index : analysis.usedImages) {
            auto desc = data.images[index].descriptor;
            if (hints && index < hints->transientInputAttachmentImages.size() && hints->transientInputAttachmentImages[index])
                desc.usage |= ImageUsageFlagBit::INPUT_ATTACHMENT;
            if (desc.samples == SampleCount::X1 && desc.format != PixelFormat::R8_UNORM && desc.format != PixelFormat::R16_SFLOAT &&
                desc.format != PixelFormat::RG16_SFLOAT && desc.format != PixelFormat::RG32_SFLOAT &&
                desc.format != PixelFormat::RGBA16_SFLOAT && desc.format != PixelFormat::RGBA32_SFLOAT &&
                desc.format != PixelFormat::R32_SFLOAT && !(desc.format == PixelFormat::D32 && desc.usage.TestBit(ImageUsageFlagBit::SAMPLED)))
                continue;
            VkImageFormatProperties properties{};
            const auto              status = device.GetImageFormatProperties2D(FromPixelFormat(desc.format), FromImageUsageFlags(desc.usage), properties);
            if (status == VK_ERROR_FORMAT_NOT_SUPPORTED)
                return FrameError{FrameErrorCode::UNSUPPORTED, "Image format/usage combination is unavailable"};
            if (status != VK_SUCCESS)
                return VulkanFrameError(status, FrameErrorCode::COMPILE_FAILED);
            if (!(properties.sampleCounts & FromSampleCount(desc.samples)) || desc.extent.width > properties.maxExtent.width ||
                desc.extent.height > properties.maxExtent.height || desc.arrayLayers > properties.maxArrayLayers ||
                desc.mipLevels > properties.maxMipLevels)
                return FrameError{FrameErrorCode::UNSUPPORTED, "Image exceeds device format limits"};
        }
        auto allocated = [&] {
            SKY_PROFILE_NAME("VkCompile::TransientAcquire")
            return device.GetTransientPool().Acquire(data, analysis, epoch, hints);
        }();
        if (auto *error = std::get_if<FrameError>(&allocated))
            return std::move(*error);
        bindings = std::move(std::get<FrameResourceBindings>(allocated));
        buffers.resize(data.buffers.size());
        bufferStates.resize(data.buffers.size());
        images.resize(data.images.size());
        imageStates.resize(data.images.size());
        aliasBufferPreds.assign(data.buffers.size(), {});
        aliasImagePreds.assign(data.images.size(), {});
        aliasBufferActivated.assign(data.buffers.size(), 0);
        aliasImageActivated.assign(data.images.size(), 0);
        for (const auto &dep : bindings.heapAliasDependencies) {
            const uint32_t prevPhys = dep.prevIsImage ? bindings.imageBacking[dep.prevResource] : bindings.bufferBacking[dep.prevResource];
            const uint32_t nextPhys = dep.nextIsImage ? bindings.imageBacking[dep.nextResource] : bindings.bufferBacking[dep.nextResource];
            if (dep.nextIsImage)
                aliasImagePreds[nextPhys].push_back({dep.prevIsImage, prevPhys});
            else
                aliasBufferPreds[nextPhys].push_back({dep.prevIsImage, prevPhys});
        }
        for (auto i : analysis.usedBuffers) {
            const auto &input = data.buffers[i];
            if (!bindings.buffers[i] || bindings.buffers[i]->GetDevice() != &device || bindings.buffers[i]->GetSize() != input.size)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            auto      *buffer = static_cast<VulkanBuffer *>(bindings.buffers[i].Get());
            const bool host   = input.initial == CopyBufferState::HOST_READ || input.initial == CopyBufferState::HOST_WRITE ||
                              input.final == CopyBufferState::HOST_READ || input.final == CopyBufferState::HOST_WRITE;
            if (host && !buffer->IsHostCoherent())
                return FrameError{FrameErrorCode::UNSUPPORTED};
            buffers[i]      = buffer;
            bufferStates[i] = BufferAccess(input.initial);
        }
        for (auto i : analysis.usedImages) {
            const auto &input = data.images[i];
            if (!bindings.images[i] || bindings.images[i]->GetDevice() != &device)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            auto *image = static_cast<VulkanImage *>(bindings.images[i].Get());
            if (!image->IsOwned() && !input.image.IsBorrowed())
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            const auto &actual = image->GetDescriptor();
            const auto &desc   = i < bindings.effectiveImageDescriptors.size() ? bindings.effectiveImageDescriptors[i] : input.descriptor;
            if (!IsSameImageStorage(desc, actual))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            if (input.descriptor.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
                return FrameError{FrameErrorCode::UNSUPPORTED};
            auto validUsage = [&](ImageLayout state) {
                return state == ImageLayout::SHADER_READ_ONLY          ? desc.usage.TestBit(ImageUsageFlagBit::SAMPLED)
                       : state == ImageLayout::COLOR_ATTACHMENT        ? desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET)
                       : state == ImageLayout::DEPTH_STENCIL_ATTACHMENT || state == ImageLayout::DEPTH_STENCIL_READ_ONLY
                           ? desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL)
                       : state == ImageLayout::TRANSFER_SRC ? desc.usage.TestBit(ImageUsageFlagBit::TRANSFER_SRC)
                       : state == ImageLayout::TRANSFER_DST ? desc.usage.TestBit(ImageUsageFlagBit::TRANSFER_DST)
                                                            : true;
            };
            const auto count = desc.mipLevels * desc.arrayLayers;
            for (uint32_t subresource = 0; subresource < count; ++subresource) {
                if (!ImageBoundary(input.initial.At(subresource)) || !ImageBoundary(input.final.At(subresource)))
                    return FrameError{FrameErrorCode::UNSUPPORTED};
                if (!validUsage(input.initial.At(subresource)) || !validUsage(input.final.At(subresource)))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            }
            images[i] = image;
            if (bindings.imageBacking[i] == i) {
                imageStates[i].reserve(count);
                for (uint32_t subresource = 0; subresource < count; ++subresource)
                    imageStates[i].push_back(FromImageLayout(input.initial.At(subresource)));
            }
        }
        return {};
    }
    VulkanResourceAccess VulkanGraphResources::ActivateAliasedBuffer(uint32_t index, VulkanBarriers &out)
    {
        index = bindings.bufferBacking[index];
        if (aliasBufferActivated[index] || aliasBufferPreds[index].empty())
            return {};
        aliasBufferActivated[index] = 1;
        VkPipelineStageFlags2 srcStage  = VK_PIPELINE_STAGE_2_NONE;
        VkAccessFlags2        srcAccess = VK_ACCESS_2_NONE;
        for (const auto &pred : aliasBufferPreds[index]) {
            if (pred.isImage) {
                for (const auto state : imageStates[pred.physical]) {
                    const auto acc = ImageAccess(state);
                    srcStage |= acc.stage;
                    srcAccess |= acc.access;
                }
            } else {
                srcStage |= bufferStates[pred.physical].stage;
                srcAccess |= bufferStates[pred.physical].access;
            }
        }
        if (srcStage == VK_PIPELINE_STAGE_2_NONE) {
            srcStage  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            srcAccess = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        }
        VkMemoryBarrier2 mem{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mem.srcStageMask  = srcStage;
        mem.srcAccessMask = srcAccess;
        mem.dstStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mem.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        out.memory.push_back(mem);
        return {srcStage, srcAccess};
    }
    VulkanResourceAccess VulkanGraphResources::ActivateAliasedImage(uint32_t index, VulkanBarriers &out)
    {
        index = bindings.imageBacking[index];
        if (aliasImageActivated[index] || aliasImagePreds[index].empty())
            return {};
        aliasImageActivated[index] = 1;
        VkPipelineStageFlags2 srcStage  = VK_PIPELINE_STAGE_2_NONE;
        VkAccessFlags2        srcAccess = VK_ACCESS_2_NONE;
        for (const auto &pred : aliasImagePreds[index]) {
            if (pred.isImage) {
                for (const auto state : imageStates[pred.physical]) {
                    const auto acc = ImageAccess(state);
                    srcStage |= acc.stage;
                    srcAccess |= acc.access;
                }
            } else {
                srcStage |= bufferStates[pred.physical].stage;
                srcAccess |= bufferStates[pred.physical].access;
            }
        }
        if (srcStage == VK_PIPELINE_STAGE_2_NONE) {
            srcStage  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            srcAccess = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        }
        VkMemoryBarrier2 mem{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mem.srcStageMask  = srcStage;
        mem.srcAccessMask = srcAccess;
        mem.dstStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mem.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        out.memory.push_back(mem);
        return {srcStage, srcAccess};
    }
    void VulkanGraphResources::BufferBarrier(
        uint32_t index, CopyBufferState target, VulkanBarriers &out, VkPipelineStageFlags2 stages, VkAccessFlags2 access)
    {
        const auto             aliasSrc = ActivateAliasedBuffer(index, out);
        index                           = bindings.bufferBacking[index];
        const auto             from     = bufferStates[index];
        const auto             to       = BufferAccess(target);
        VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
        barrier.srcStageMask        = from.stage | aliasSrc.stage;
        barrier.srcAccessMask       = from.access | aliasSrc.access;
        barrier.dstStageMask        = stages ? stages : to.stage;
        barrier.dstAccessMask       = access ? access : to.access;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer                                            = buffers[index]->GetNativeHandle();
        barrier.size                                              = VK_WHOLE_SIZE;
        out.buffers.push_back(barrier);
        bufferStates[index] = {barrier.dstStageMask, barrier.dstAccessMask};
    }
    void VulkanGraphResources::SetImageState(uint32_t index, uint32_t subresource, ImageLayout state)
    {
        imageStates[bindings.imageBacking[index]][subresource] = FromImageLayout(state);
    }
    void VulkanGraphResources::ImageBarrier(uint32_t index, VkImageLayout target, VulkanBarriers &out, const ImageSubRange &range)
    {
        const auto  aliasSrc = ActivateAliasedImage(index, out);
        index                = bindings.imageBacking[index];
        const auto &desc     = images[index]->GetDescriptor();
        auto       &states   = imageStates[index];
        for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer) {
            for (uint32_t mip = range.baseLevel; mip < range.baseLevel + range.levels;) {
                const auto old   = states[layer * desc.mipLevels + mip];
                const auto first = mip++;
                while (mip < range.baseLevel + range.levels && states[layer * desc.mipLevels + mip] == old)
                    ++mip;
                if (old == target &&
                    (target == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || target == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL))
                    continue;
                const auto            from = ImageAccess(old), to = ImageAccess(target);
                VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                barrier.srcStageMask        = from.stage | aliasSrc.stage;
                barrier.srcAccessMask       = from.access | aliasSrc.access;
                barrier.dstStageMask        = to.stage;
                barrier.dstAccessMask       = to.access;
                barrier.oldLayout           = old;
                barrier.newLayout           = target;
                barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image                                             = images[index]->GetNativeHandle();
                barrier.subresourceRange                                  = {
                    static_cast<VkImageAspectFlags>(desc.format == PixelFormat::D32 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), first,
                    mip - first, layer, 1};
                out.images.push_back(barrier);
                std::fill(states.begin() + layer * desc.mipLevels + first, states.begin() + layer * desc.mipLevels + mip, target);
            }
        }
    }
    void VulkanGraphResources::ImageBarrier(uint32_t index, ImageLayout target, VulkanBarriers &out, const ImageSubRange &range)
    {
        ImageBarrier(index, FromImageLayout(target), out, range);
    }
    void VulkanGraphResources::TransferInputs(const FramePassResourceUses &uses, VulkanBarriers &out)
    {
        std::vector<bool> used(buffers.size());
        for (const auto &use : uses.buffers) {
            const auto physical = bindings.bufferBacking[use.range.buffer.index];
            if (!used[physical])
                BufferBarrier(use.range.buffer.index,
                              use.kind == FrameBufferUseKind::COPY_SOURCE ? CopyBufferState::COPY_SOURCE : CopyBufferState::COPY_DESTINATION, out);
            used[physical] = true;
        }
        for (const auto &use : uses.images)
            ImageBarrier(use.image.index, use.kind == FrameImageUseKind::COPY_SOURCE ? ImageLayout::TRANSFER_SRC : ImageLayout::TRANSFER_DST, out,
                         use.range);
    }
    std::variant<FrameError, VulkanTransferStep> VulkanGraphResources::Copy(const BufferCopyPass &pass, const FramePassResourceUses &uses)
    {
        auto *source      = buffers[pass.source.index];
        auto *destination = buffers[pass.destination.index];
        if (!source->GetDescriptor().usage.TestBit(BufferUsageFlagBit::TRANSFER_SRC) ||
            !destination->GetDescriptor().usage.TestBit(BufferUsageFlagBit::TRANSFER_DST))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        VulkanTransferStep step;
        TransferInputs(uses, step.before);
        step.source       = source->GetNativeHandle();
        step.destination  = destination->GetNativeHandle();
        step.bufferRegion = {pass.sourceOffset, pass.destinationOffset, pass.size};
        return step;
    }
    std::variant<FrameError, VulkanTransferStep> VulkanGraphResources::Copy(const BufferImageCopyPass &pass, const FramePassResourceUses &uses)
    {
        const bool upload = pass.direction == ImageCopyDirection::BUFFER_TO_IMAGE;
        auto      *buffer = buffers[pass.buffer.index];
        auto      *image  = images[pass.image.index];
        if (!buffer->GetDescriptor().usage.TestBit(upload ? BufferUsageFlagBit::TRANSFER_SRC : BufferUsageFlagBit::TRANSFER_DST) ||
            !image->GetDescriptor().usage.TestBit(upload ? ImageUsageFlagBit::TRANSFER_DST : ImageUsageFlagBit::TRANSFER_SRC))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        VulkanTransferStep step;
        TransferInputs(uses, step.before);
        (upload ? step.source : step.destination) = buffer->GetNativeHandle();
        step.image                                = image->GetNativeHandle();
        step.imageRegion.bufferOffset             = pass.region.bufferOffset;
        step.imageRegion.bufferRowLength          = pass.region.bufferRowLength;
        step.imageRegion.bufferImageHeight        = pass.region.bufferImageHeight;
        step.imageRegion.imageOffset              = {pass.region.imageOffset.x, pass.region.imageOffset.y, 0};
        step.imageRegion.imageSubresource         = {VK_IMAGE_ASPECT_COLOR_BIT, pass.region.subRange.level, pass.region.subRange.baseLayer, 1};
        step.imageRegion.imageExtent              = {pass.region.imageExtent.width, pass.region.imageExtent.height, 1};
        return step;
    }
    void VulkanGraphResources::Finish(const FrameGraphAnalysis &analysis, VulkanBarriers &out)
    {
        for (auto index : analysis.usedBuffers)
            if (bindings.bufferBacking[index] == index && !data.buffers[index].transient)
                BufferBarrier(index, data.buffers[index].final, out);
        for (auto index : analysis.usedImages)
            if (bindings.imageBacking[index] == index && !data.images[index].transient) {
                const auto &desc = data.images[index].descriptor;
                for (uint32_t layer = 0; layer < desc.arrayLayers; ++layer)
                    for (uint32_t mip = 0; mip < desc.mipLevels;) {
                        const auto target = data.images[index].final.At(layer * desc.mipLevels + mip);
                        const auto first  = mip++;
                        while (mip < desc.mipLevels && data.images[index].final.At(layer * desc.mipLevels + mip) == target)
                            ++mip;
                        ImageBarrier(index, target, out, {first, mip - first, layer, 1});
                    }
            }
    }
    std::optional<FrameError> VulkanGraphResources::RasterInputs(const FramePassResourceUses &uses,
                                                                 VulkanBarriers              &out,
                                                                 std::optional<uint32_t>      readOnlyDepthPhysical)
    {
        std::vector<VulkanResourceAccess> reads(buffers.size());
        for (const auto &use : uses.buffers) {
            const auto index = use.range.buffer.index;
            if (!buffers[index]->GetDescriptor().usage.TestBit(FrameBufferUseUsage(use.kind)))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster buffer lacks its declared usage"};
            auto &read = reads[bindings.bufferBacking[index]];
            if (use.kind == FrameBufferUseKind::INDIRECT) {
                read.stage |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
                read.access |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
            } else if (use.kind == FrameBufferUseKind::VERTEX || use.kind == FrameBufferUseKind::INDEX) {
                read.stage |= VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
                read.access |= use.kind == FrameBufferUseKind::VERTEX ? VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT : VK_ACCESS_2_INDEX_READ_BIT;
            } else {
                if (!use.stages || use.stages.TestBit(ShaderStageFlagBit::VS))
                    read.stage |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
                if (!use.stages || use.stages.TestBit(ShaderStageFlagBit::FS))
                    read.stage |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                read.access |= use.kind == FrameBufferUseKind::UNIFORM ? VK_ACCESS_2_UNIFORM_READ_BIT : VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
            }
        }
        for (uint32_t i = 0; i < reads.size(); ++i)
            if (reads[i].access)
                BufferBarrier(i, CopyBufferState::RASTER_READ, out, reads[i].stage, reads[i].access);
        for (const auto &use : uses.images) {
            if (use.kind == FrameImageUseKind::SAMPLED) {
                if (!images[use.image.index]->GetDescriptor().usage.TestBit(ImageUsageFlagBit::SAMPLED))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid sampled image usage"};
                const bool coSampledDepth = readOnlyDepthPhysical && bindings.imageBacking[use.image.index] == *readOnlyDepthPhysical;
                ImageBarrier(use.image.index, coSampledDepth ? ImageLayout::DEPTH_STENCIL_READ_ONLY : ImageLayout::SHADER_READ_ONLY, out, use.range);
            } else if (use.kind == FrameImageUseKind::INPUT_ATTACHMENT) {
                if (!images[use.image.index]->GetDescriptor().usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Input attachment image lacks INPUT_ATTACHMENT usage"};
            }
        }
        return {};
    }
    std::optional<FrameError> VulkanGraphResources::ShaderInputs(const FramePassResourceUses &uses, VulkanBarriers &out)
    {
        std::vector<VulkanResourceAccess> accesses(buffers.size());
        std::vector<CopyBufferState>      states(buffers.size(), CopyBufferState::SHADER_READ);
        for (const auto &use : uses.buffers) {
            const auto logical = use.range.buffer.index;
            if (!buffers[logical]->GetDescriptor().usage.TestBit(FrameBufferUseUsage(use.kind)))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Shader buffer lacks its declared usage"};
            const auto physical = bindings.bufferBacking[logical];
            auto      &access   = accesses[physical];
            if (use.kind == FrameBufferUseKind::INDIRECT) {
                access.stage |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
                access.access |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
                continue;
            }
            if (!use.stages)
                access.stage |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            if (use.stages.TestBit(ShaderStageFlagBit::VS))
                access.stage |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
            if (use.stages.TestBit(ShaderStageFlagBit::FS))
                access.stage |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            if (use.stages.TestBit(ShaderStageFlagBit::CS))
                access.stage |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            if (use.kind == FrameBufferUseKind::UNIFORM)
                access.access |= VK_ACCESS_2_UNIFORM_READ_BIT;
            else {
                if (use.access != FrameAccessMode::WRITE)
                    access.access |= VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
                if (use.access != FrameAccessMode::READ)
                    access.access |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
                if (use.resourceAccess != ShaderResourceAccess::READ_ONLY)
                    states[physical] = CopyBufferState::UNORDERED_ACCESS;
            }
        }
        for (uint32_t i = 0; i < accesses.size(); ++i)
            if (accesses[i].access)
                BufferBarrier(i, states[i], out, accesses[i].stage, accesses[i].access);
        for (const auto &use : uses.images) {
            const bool storage = use.kind == FrameImageUseKind::STORAGE;
            if (!images[use.image.index]->GetDescriptor().usage.TestBit(storage ? ImageUsageFlagBit::STORAGE : ImageUsageFlagBit::SAMPLED))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Shader image lacks its declared usage"};
            ImageBarrier(use.image.index, storage ? ImageLayout::GENERAL : ImageLayout::SHADER_READ_ONLY, out, use.range);
        }
        return {};
    }
    std::variant<FrameError, VulkanFrameBindings> VulkanGraphResources::ResolveBindings(VulkanDeviceFrameContext              &context,
                                                                                        const DeviceFrameLease                &lease,
                                                                                        VulkanShader                          &shader,
                                                                                        const FrameBindingGroups              &groups,
                                                                                        std::optional<uint32_t>                readOnlyDepthPhysical,
                                                                                        const VulkanInputAttachmentContext    *inputCtx,
                                                                                        std::vector<VulkanDynamicOffsetPatch> *outDynamicPatches)
    {
        SKY_PROFILE_NAME("VkCompile::ResolveBindings")
        VulkanFrameBindings result;
        result.sets.reserve(MAX_SHADER_SETS);
        if (outDynamicPatches)
            outDynamicPatches->clear();
        struct UnsortedPatch {
            uint32_t     physicalSet    = 0;
            uint32_t     offsetIndex    = 0;
            uint32_t     logicalSet     = 0;
            uint32_t     logicalBinding = 0;
            VkDeviceSize alignment      = 1;
        };
        std::vector<UnsortedPatch> rawPatches;
        for (uint32_t logicalSet = 0; logicalSet < groups.size(); ++logicalSet) {
            const auto &use = groups[logicalSet];
            if (!use.group)
                continue;
            const auto &group      = use.group->GetData();
            const auto  findBuffer = [&](uint32_t binding) {
                return std::ranges::find_if(group.buffers, [&](const auto &value) { return value.binding == binding; });
            };
            const auto dynamicOffset = [&](uint32_t binding) {
                const auto found = std::ranges::find_if(use.bufferUses, [&](const auto &value) { return value.binding == binding; });
                return found == use.bufferUses.end() ? 0u : found->dynamicOffset;
            };
            uint32_t depthOverride  = UINT32_MAX;
            uint64_t inputLayoutKey = 0;
            for (size_t imgIdx = 0; imgIdx < group.images.size(); ++imgIdx) {
                const auto &img      = group.images[imgIdx];
                const auto  physical = bindings.imageBacking[img.image.index];
                if (readOnlyDepthPhysical && physical == *readOnlyDepthPhysical)
                    depthOverride = *readOnlyDepthPhysical;
                if (img.kind == FrameImageBindingKind::INPUT_ATTACHMENT && inputCtx) {
                    const bool     isDepthImg = images[img.image.index]->GetDescriptor().format == PixelFormat::D32;
                    const uint64_t mode       = inputCtx->dynamicLocalRead
                                                    ? ((isDepthImg && !inputCtx->depthUsesLocalRead) ? 3ull : 1ull)
                                                    : (inputCtx->HasGeneral(physical) ? 2ull : 0ull);
                    inputLayoutKey |= (mode << ((imgIdx & 15u) * 2u));
                }
            }
            const BindingGroupKey ptrKey{use.group.get(), depthOverride, inputLayoutKey};
            const CachedBindingGroup *cachedPtr = nullptr;
            if (const auto fast = bindingGroupsByPtr.find(ptrKey); fast != bindingGroupsByPtr.end()) {
                cachedPtr = fast->second;
            } else if (const auto found = bindingGroups.find(ptrKey); found != bindingGroups.end()) {
                bindingGroupsByPtr.emplace(ptrKey, &found->second);
                cachedPtr = &found->second;
            } else {
                CachedBindingGroup built;
                auto              &snapshot = built.bindings;
                for (const auto &[physicalSet, setPlan] : shader.GetBindingPlan().sets) {
                    if (setPlan.logicalSet != logicalSet)
                        continue;
                    auto allocation = context.AllocateDescriptorSet(lease, shader, physicalSet);
                    if (const auto *error = std::get_if<FrameError>(&allocation))
                        return *error;
                    VulkanDescriptorSet                 native{physicalSet, std::get<VkDescriptorSet>(allocation)};
                    std::vector<VkWriteDescriptorSet>   writes;
                    std::vector<VkDescriptorBufferInfo> bufferInfos;
                    std::vector<VkDescriptorImageInfo>  imageInfos;
                    writes.reserve(setPlan.bindings.size());
                    bufferInfos.reserve(setPlan.bindings.size());
                    imageInfos.reserve(setPlan.bindings.size());
                    const auto setIndex = static_cast<uint32_t>(snapshot.sets.size());
                    for (const auto &planned : setPlan.bindings) {
                        if (planned.count != 1)
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Graph descriptor arrays are not supported"};
                        if (planned.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC ||
                            planned.type == ShaderResourceType::STORAGE_BUFFER_DYNAMIC) {
                            const auto dynAlign = std::max<VkDeviceSize>(1, planned.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC
                                                                                ? device.GetLimits().minUniformBufferOffsetAlignment
                                                                                : device.GetLimits().minStorageBufferOffsetAlignment);
                            built.dynamicSlots.push_back({setIndex, planned.logicalBinding, dynAlign});
                        }
                        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                        write.dstSet          = native.descriptor;
                        write.dstBinding      = planned.physicalBinding;
                        write.descriptorCount = 1;
                        write.descriptorType  = FromShaderResourceType(planned.type);
                        const bool uniform =
                            planned.type == ShaderResourceType::UNIFORM_BUFFER || planned.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
                        const bool storage =
                            planned.type == ShaderResourceType::STORAGE_BUFFER || planned.type == ShaderResourceType::STORAGE_BUFFER_DYNAMIC;
                        if (uniform || storage) {
                            const auto binding = findBuffer(planned.logicalBinding);
                            if (binding == group.buffers.end())
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing logical buffer binding"};
                            const auto *resource  = buffers[binding->range.buffer.index];
                            const auto  alignment = std::max<VkDeviceSize>(1, uniform ? device.GetLimits().minUniformBufferOffsetAlignment
                                                                                      : device.GetLimits().minStorageBufferOffsetAlignment);
                            const auto  maximum   = uniform ? device.GetLimits().maxUniformBufferRange : device.GetLimits().maxStorageBufferRange;
                            if (!resource->GetDescriptor().usage.TestBit(uniform ? BufferUsageFlagBit::UNIFORM : BufferUsageFlagBit::STORAGE) ||
                                binding->range.offset % alignment || binding->range.size > maximum)
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid Vulkan buffer usage/alignment/range"};
                            bufferInfos.push_back({resource->GetNativeHandle(), binding->range.offset, binding->range.size});
                            write.pBufferInfo = &bufferInfos.back();
                        } else if (planned.type == ShaderResourceType::SAMPLED_IMAGE || planned.type == ShaderResourceType::STORAGE_IMAGE) {
                            const auto binding =
                                std::ranges::find_if(group.images, [&](const auto &value) { return value.binding == planned.logicalBinding; });
                            if (binding == group.images.end())
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing logical image binding"};
                            const bool storageImage = planned.type == ShaderResourceType::STORAGE_IMAGE;
                            auto       normalized   = ResolveDeclaredView({logicalSet, binding->binding, binding->image, binding->view}, storageImage);
                            if (const auto *error = std::get_if<FrameError>(&normalized))
                                return *error;
                            auto view = ImageView(binding->image.index, std::get<RasterImageView>(normalized));
                            if (const auto *error = std::get_if<FrameError>(&view))
                                return *error;
                            const bool coSampledDepth = depthOverride != UINT32_MAX && bindings.imageBacking[binding->image.index] == depthOverride;
                            const VkImageLayout layout = storageImage   ? VK_IMAGE_LAYOUT_GENERAL
                                                         : coSampledDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                          : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            imageInfos.push_back({VK_NULL_HANDLE, std::get<VkImageView>(view), layout});
                            write.pImageInfo = &imageInfos.back();
                        } else if (planned.type == ShaderResourceType::INPUT_ATTACHMENT) {
                            const auto binding =
                                std::ranges::find_if(group.images, [&](const auto &value) { return value.binding == planned.logicalBinding; });
                            if (binding == group.images.end() || binding->kind != FrameImageBindingKind::INPUT_ATTACHMENT)
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing logical input attachment binding"};
                            const auto &imgDesc = images[binding->image.index]->GetDescriptor();
                            if (!imgDesc.usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT))
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Input attachment image lacks INPUT_ATTACHMENT usage"};
                            auto view = AttachmentView(binding->image, {binding->view.baseMip, binding->view.baseLayer});
                            if (const auto *error = std::get_if<FrameError>(&view))
                                return *error;
                            const uint32_t physical = bindings.imageBacking[binding->image.index];
                            VkImageLayout  layout   = imgDesc.format == PixelFormat::D32 ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                                         : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            if (inputCtx && inputCtx->dynamicLocalRead) {
                                if (imgDesc.format == PixelFormat::D32 && !inputCtx->depthUsesLocalRead) {
                                    layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
                                } else {
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
                                    layout = VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR;
#else
                                    layout = VK_IMAGE_LAYOUT_GENERAL;
#endif
                                }
                            } else if (inputCtx && inputCtx->HasGeneral(physical)) {
                                layout = VK_IMAGE_LAYOUT_GENERAL;
                            }
                            imageInfos.push_back({VK_NULL_HANDLE, std::get<VkImageView>(view), layout});
                            write.pImageInfo = &imageInfos.back();
                        } else if (planned.type == ShaderResourceType::SAMPLER) {
                            const auto binding =
                                std::ranges::find_if(group.samplers, [&](const auto &value) { return value.binding == planned.logicalBinding; });
                            if (binding == group.samplers.end() || !binding->sampler || binding->sampler->GetDevice() != &device)
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing or foreign logical sampler"};
                            const auto handle = static_cast<const VulkanSampler *>(binding->sampler.Get())->GetNativeHandle();
                            if (!handle)
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid Vulkan sampler"};
                            imageInfos.push_back({handle, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED});
                            write.pImageInfo = &imageInfos.back();
                        } else
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Unsupported Vulkan descriptor kind"};
                        writes.push_back(write);
                    }
                    if (!writes.empty())
                        device.GetDeviceFn().vkUpdateDescriptorSets(device.GetNativeHandle(), static_cast<uint32_t>(writes.size()), writes.data(), 0,
                                                                    nullptr);
                    snapshot.sets.push_back(std::move(native));
                }
                const auto [entry, _] = bindingGroups.emplace(ptrKey, std::move(built));
                bindingGroupsByPtr.emplace(ptrKey, &entry->second);
                cachedPtr = &entry->second;
            }
            if (cachedPtr->dynamicSlots.empty()) {
                for (const auto &materialized : cachedPtr->bindings.sets)
                    result.sets.push_back(materialized);
            } else {
                const size_t base = result.sets.size();
                for (const auto &materialized : cachedPtr->bindings.sets)
                    result.sets.push_back(materialized);
                for (const auto &slot : cachedPtr->dynamicSlots) {
                    const auto offset = dynamicOffset(slot.logicalBinding);
                    if (offset % slot.alignment)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Misaligned Vulkan dynamic buffer offset"};
                    auto          &targetSet = result.sets[base + slot.setIndex];
                    const uint32_t offsetIdx = targetSet.OffsetsCount();
                    targetSet.PushOffset(offset);
                    if (outDynamicPatches)
                        rawPatches.push_back({targetSet.set, offsetIdx, logicalSet, slot.logicalBinding, slot.alignment});
                }
            }
        }
        if (result.sets.size() > 1) {
            bool sorted = true;
            for (size_t i = 1; i < result.sets.size(); ++i) {
                if (result.sets[i].set < result.sets[i - 1].set) {
                    sorted = false;
                    break;
                }
            }
            if (!sorted)
                std::sort(result.sets.begin(), result.sets.end(), [](const auto &a, const auto &b) { return a.set < b.set; });
        }
        if (outDynamicPatches && !rawPatches.empty()) {
            outDynamicPatches->reserve(rawPatches.size());
            for (const auto &p : rawPatches) {
                for (uint32_t idx = 0; idx < result.sets.size(); ++idx) {
                    if (result.sets[idx].set == p.physicalSet) {
                        outDynamicPatches->push_back({idx, p.offsetIndex, p.logicalSet, p.logicalBinding, p.alignment});
                        break;
                    }
                }
            }
        }
        return result;
    }
    std::variant<FrameError, RasterImageView> VulkanGraphResources::ResolveDeclaredView(const FrameImageBinding &binding, bool storage) const
    {
        return ResolveFrameImageView(binding, images[binding.image.index]->GetDescriptor(), storage);
    }
    std::variant<FrameError, VkImageView>
    VulkanGraphResources::AttachmentView(GraphImageHandle image, const RasterAttachmentView &view, VulkanImageViewKey *outKey)
    {
        auto resolved = ResolveRasterAttachmentView(view, images[image.index]->GetDescriptor());
        if (auto *error = std::get_if<FrameError>(&resolved))
            return std::move(*error);
        return ImageView(image.index, {ImageViewType::VIEW_2D, view.mip, 1, view.layer, 1}, outKey);
    }
    std::variant<FrameError, VkImageView>
    VulkanGraphResources::ImageView(uint32_t index, const RasterImageView &range, VulkanImageViewKey *outKey)
    {
        auto                    *image = images[index];
        const VulkanImageViewKey key{range.type == ImageViewType::VIEW_2D_ARRAY ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                                     VkImageAspectFlags(image->GetDescriptor().format == PixelFormat::D32 ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                                                          : VK_IMAGE_ASPECT_COLOR_BIT),
                                     range.baseMip, range.mipCount, range.baseLayer, range.layerCount};
        if (outKey)
            *outKey = key;
        VkImageView nativeView = VK_NULL_HANDLE;
        const auto  status     = image->GetOrCreateView(key, nativeView);
        if (status != VK_SUCCESS)
            return VulkanFrameError(status, FrameErrorCode::COMPILE_FAILED);
        return nativeView;
    }
    std::variant<FrameError, std::vector<VulkanDraw>> ResolveVulkanDraws(VulkanDevice                       &device,
                                                                         VulkanDeviceFrameContext           &context,
                                                                         const DeviceFrameLease             &lease,
                                                                         VulkanGraphResources               &resources,
                                                                         const FrameRasterPass              &pass,
                                                                         const ResolvedRasterColors         &colors,
                                                                         VkExtent2D                          extent,
                                                                         const SubpassInfo                  *subpass,
                                                                         const VulkanDynamicDrawScope       *dynamicScope,
                                                                         const VulkanInputAttachmentContext *inputCtx)
    {
        SKY_PROFILE_NAME("VkCompile::ResolveVulkanDraws")
        std::vector<VulkanDraw> result;
        result.reserve(pass.draws.size());
        auto                    less = [](const RasterDraw *a, const RasterDraw *b) { return RasterPipelineLess(*a, *b); };
        std::map<const RasterDraw *, CounterPtr<VulkanGraphicsPipeline>, decltype(less)> pipelines(less);
        const auto readOnlyDepthPhysical =
            (pass.depth && pass.depth->readOnly) ? std::optional<uint32_t>{resources.bindings.imageBacking[pass.depth->image.index]}
                                                 : std::optional<uint32_t>{};
        const auto blendEq = [](const BlendState &a, const BlendState &b) {
            return std::tie(a.blendEn, a.writeMask, a.srcColor, a.dstColor, a.srcAlpha, a.dstAlpha, a.colorBlendOp, a.alphaBlendOp) ==
                   std::tie(b.blendEn, b.writeMask, b.srcColor, b.dstColor, b.srcAlpha, b.dstAlpha, b.colorBlendOp, b.alphaBlendOp);
        };
        const auto samePipeline = [&](const RasterDraw &a, const RasterDraw &b) {
            if (a.shader.Get() != b.shader.Get() || !blendEq(a.blend, b.blend) || a.depth != b.depth ||
                a.blendStates.size() != b.blendStates.size() || a.vertices.size() != b.vertices.size() ||
                a.attributes.size() != b.attributes.size())
                return false;
            for (size_t i = 0; i < a.blendStates.size(); ++i)
                if (!blendEq(a.blendStates[i], b.blendStates[i]))
                    return false;
            for (size_t i = 0; i < a.vertices.size(); ++i)
                if (a.vertices[i].stride != b.vertices[i].stride || a.vertices[i].rate != b.vertices[i].rate)
                    return false;
            return a.attributes == b.attributes;
        };
        struct BindingCacheEntry {
            const Shader                                               *shader = nullptr;
            std::array<const FrameBindingGroup *, MAX_SHADER_SETS>      groups{};
            std::array<VulkanDescriptorSet, VulkanDraw::MAX_INLINE_SETS> sets{};
            uint32_t                                                    setCount = 0;
            std::vector<VulkanDynamicOffsetPatch>                       dynamicPatches;
        };
        const RasterDraw                  *lastPipelineDraw = nullptr;
        CounterPtr<VulkanGraphicsPipeline> lastPipeline;
        std::vector<BindingCacheEntry>     bindingCache;
        bindingCache.reserve(32);
        for (const auto &draw : pass.draws) {
            if (!draw.shader || draw.shader->GetDevice() != &device)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            auto *shader = static_cast<VulkanShader *>(draw.shader.Get());
            if (!shader->GetVertexFunction() || !shader->GetFragmentFunction() || shader->GetComputeFunction())
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            if (shader->GetVertexFunction()->GetStage() != ShaderStageFlagBit::VS ||
                shader->GetFragmentFunction()->GetStage() != ShaderStageFlagBit::FS)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            for (uint32_t i = 0; i < colors.count; ++i) {
                const auto &blend = ResolveDrawBlendState(draw, i);
                if (blend.srcColor >= BlendFactor::SRC1_COLOR || blend.dstColor >= BlendFactor::SRC1_COLOR ||
                    blend.srcAlpha >= BlendFactor::SRC1_COLOR || blend.dstAlpha >= BlendFactor::SRC1_COLOR)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Dual-source blending is not implemented"};
                if (i > 0 && !device.HasIndependentBlend() && !blendEq(blend, ResolveDrawBlendState(draw, 0)))
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Vulkan device does not support independentBlend"};
            }
            CounterPtr<VulkanGraphicsPipeline> pipeline;
            if (lastPipelineDraw && samePipeline(*lastPipelineDraw, draw)) {
                pipeline = lastPipeline;
            } else {
                auto &slot = pipelines[&draw];
                if (!slot) {
                    uint32_t maxColorLoc = 0;
                    for (uint32_t i = 0; i < colors.count; ++i)
                        maxColorLoc = std::max(maxColorLoc, colors.attachments[i].slot + 1);
                    const bool                   useUnion = dynamicScope != nullptr;
                    const uint32_t               psoColors = useUnion ? dynamicScope->unionFormat.numColors : maxColorLoc;
                    auto                         state    = RasterPipelineState(draw, psoColors);
            GraphicsPipeline::Descriptor descriptor;
            descriptor.state  = &state;
            descriptor.shader = shader;
            const auto sourceIndexForSlot = [&](uint32_t slot) noexcept -> uint32_t {
                for (uint32_t i = 0; i < colors.count; ++i)
                    if (colors.attachments[i].slot == slot)
                        return i;
                return UINT32_MAX;
            };
            if (useUnion) {
                descriptor.format = dynamicScope->unionFormat;
                if (dynamicScope->localRead.enabled) {
                    const BlendState fallbackBlend = colors.count ? ResolveDrawBlendState(draw, 0) : BlendState{};
                    for (uint32_t u = 0; u < psoColors; ++u) {
                        const uint32_t loc = dynamicScope->localRead.colorLocations[u];
                        if (loc != VK_ATTACHMENT_UNUSED) {
                            const uint32_t srcIdx = sourceIndexForSlot(loc);
                            state.blendStates[u]  = ResolveDrawBlendState(draw, srcIdx != UINT32_MAX ? srcIdx : 0u);
                        } else if (device.HasIndependentBlend()) {
                            state.blendStates[u]           = BlendState{};
                            state.blendStates[u].blendEn   = false;
                            state.blendStates[u].writeMask = 0;
                        } else {
                            state.blendStates[u] = fallbackBlend;
                        }
                    }
                }
            } else {
                const auto sampleImage = colors.count ? colors.attachments[0].image.index : pass.depth->image.index;
                descriptor.format.sampleCount = resources.images[sampleImage]->GetDescriptor().samples;
                descriptor.format.numColors   = maxColorLoc;
                for (uint32_t loc = 0; loc < maxColorLoc; ++loc)
                    descriptor.format.colors[loc] = PixelFormat::UNDEFINED;
                const BlendState fallbackBlend = colors.count ? ResolveDrawBlendState(draw, 0) : BlendState{};
                for (uint32_t loc = 0; loc < maxColorLoc; ++loc) {
                    const uint32_t srcIdx = sourceIndexForSlot(loc);
                    if (srcIdx != UINT32_MAX) {
                        descriptor.format.colors[loc] = resources.images[colors.attachments[srcIdx].image.index]->GetDescriptor().format;
                        state.blendStates[loc]        = ResolveDrawBlendState(draw, srcIdx);
                    } else if (device.HasIndependentBlend()) {
                        state.blendStates[loc]           = BlendState{};
                        state.blendStates[loc].blendEn   = false;
                        state.blendStates[loc].writeMask = 0;
                    } else {
                        state.blendStates[loc] = fallbackBlend;
                    }
                }
                descriptor.format.depthStencil = pass.depth ? PixelFormat::D32 : PixelFormat::UNDEFINED;
            }
                    state.multiSample.sampleCount = descriptor.format.sampleCount;
                    {
                        const uint64_t scopeKey =
                    subpass ? subpass->cacheIdentity : (dynamicScope && dynamicScope->localRead.enabled ? dynamicScope->scopeIdentity : 0);
                const uint32_t subpassKey = subpass ? subpass->subpass : 0;
                auto           cached     = device.GetFramePipelineCache().Acquire(
                    FramePipelineKey{draw, descriptor.format, lease.context.deviceEpoch, scopeKey, subpassKey},
                    [&]() -> std::variant<FrameError, CounterPtr<GraphicsPipeline>> {
                        CounterPtr<VulkanGraphicsPipeline> created(new VulkanGraphicsPipeline(device));
                        const bool                         ok =
                            subpass ? created->Init(descriptor, *subpass)
                                                            : created->Init(descriptor, dynamicScope ? &dynamicScope->localRead : nullptr);
                        if (!ok) {
                            if (created->GetCreateResult() != VK_SUCCESS)
                                return VulkanFrameError(created->GetCreateResult(), FrameErrorCode::COMPILE_FAILED);
                            return FrameError{FrameErrorCode::COMPILE_FAILED, "Graphics pipeline creation failed"};
                        }
                        return CounterPtr<GraphicsPipeline>(created.Get());
                    });
                if (auto *error = std::get_if<FrameError>(&cached))
                    return std::move(*error);
                slot.Reset(static_cast<VulkanGraphicsPipeline *>(std::get<CounterPtr<GraphicsPipeline>>(cached).Get()));
                    }
                }
                pipeline = slot;
                lastPipelineDraw = &draw;
                lastPipeline     = slot;
            }
            VkRect2D scissor{{draw.scissor.offset.x, draw.scissor.offset.y}, {draw.scissor.extent.width, draw.scissor.extent.height}};
            if (!scissor.extent.width || !scissor.extent.height)
                scissor = {{0, 0}, extent};
            if (draw.vertices.size() > MAX_VERTEX_BINDINGS)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            auto &native     = result.emplace_back();
            native.pipeline  = std::move(pipeline);
            native.command   = draw.command;
            native.scissor   = scissor;
            native.layout    = shader->GetPipelineLayout();
            native.vertexCount = static_cast<uint32_t>(draw.vertices.size());
            for (uint32_t vi = 0; vi < native.vertexCount; ++vi) {
                native.vertices[vi]      = resources.buffers[draw.vertices[vi].range.buffer.index]->GetNativeHandle();
                native.vertexOffsets[vi] = draw.vertices[vi].range.offset;
            }
            if (draw.indexed) {
                native.index       = resources.buffers[draw.indexed->range.buffer.index]->GetNativeHandle();
                native.indexOffset = draw.indexed->range.offset;
                native.indexType   = draw.indexed->type == IndexType::U16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
                native.indexed     = draw.indexed->command;
            }
            if (draw.indirect) {
                if (draw.indirect->drawCount > 1 && !device.GetFeature().multiDrawIndirect)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Vulkan device does not support multi-draw indirect"};
                if (!device.GetFeature().firstInstanceIndirect)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Vulkan device does not support indirect first instance"};
                if (draw.indirect->drawCount > device.GetLimits().maxDrawIndirectCount)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Indirect draw count exceeds Vulkan device limits"};
                const auto layout = ResolveIndirectArgumentLayout(draw.indexed ? IndirectCommandKind::DRAW_INDEXED : IndirectCommandKind::DRAW,
                                                                  draw.indirect->drawCount, draw.indirect->stride);
                if (const auto *error = std::get_if<FrameError>(&layout))
                    return *error;
                native.indirect          = resources.buffers[draw.indirect->arguments.buffer.index]->GetNativeHandle();
                native.indirectOffset    = draw.indirect->arguments.offset;
                native.indirectDrawCount = draw.indirect->drawCount;
                native.indirectStride    = std::get<IndirectArgumentLayout>(layout).stride;
            }
            std::array<const FrameBindingGroup *, MAX_SHADER_SETS> groupPtrs{};
            for (size_t i = 0; i < MAX_SHADER_SETS; ++i)
                groupPtrs[i] = draw.groups[i].group.get();
            const BindingCacheEntry *cachedEntry = nullptr;
            for (const auto &entry : bindingCache) {
                if (entry.shader == shader && entry.groups == groupPtrs) {
                    cachedEntry = &entry;
                    break;
                }
            }
            if (cachedEntry) {
                native.setCount = cachedEntry->setCount;
                for (uint32_t si = 0; si < cachedEntry->setCount; ++si)
                    native.inlineSets[si] = cachedEntry->sets[si];
                for (const auto &patch : cachedEntry->dynamicPatches) {
                    uint32_t offset = 0;
                    for (const auto &bu : draw.groups[patch.logicalSet].bufferUses) {
                        if (bu.binding == patch.logicalBinding) {
                            offset = bu.dynamicOffset;
                            break;
                        }
                    }
                    if (offset % patch.alignment)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Misaligned Vulkan dynamic buffer offset"};
                    native.inlineSets[patch.setIndex].SetOffset(patch.offsetIndex, offset);
                }
            } else {
                std::vector<VulkanDynamicOffsetPatch> patches;
                auto bindings = resources.ResolveBindings(context, lease, *shader, draw.groups, readOnlyDepthPhysical, inputCtx, &patches);
                if (const auto *error = std::get_if<FrameError>(&bindings))
                    return *error;
                auto resolved = std::get<VulkanFrameBindings>(std::move(bindings));
                native.SetBindings(resolved.sets);
                if (resolved.sets.size() <= VulkanDraw::MAX_INLINE_SETS && bindingCache.size() < 32) {
                    auto &entry    = bindingCache.emplace_back();
                    entry.shader   = shader;
                    entry.groups   = groupPtrs;
                    entry.setCount = static_cast<uint32_t>(resolved.sets.size());
                    for (uint32_t si = 0; si < entry.setCount; ++si)
                        entry.sets[si] = resolved.sets[si];
                    entry.dynamicPatches = std::move(patches);
                }
            }
        }
        return result;
    }
    std::variant<FrameError, VulkanComputeStep> ResolveVulkanCompute(VulkanDevice                &device,
                                                                     VulkanDeviceFrameContext    &context,
                                                                     const DeviceFrameLease      &lease,
                                                                     VulkanGraphResources        &resources,
                                                                     const FrameComputePass      &pass,
                                                                     const FramePassResourceUses &uses)
    {
        if (!pass.shader || pass.shader->GetDevice() != &device)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Compute shader belongs to another device"};
        auto *shader = static_cast<VulkanShader *>(pass.shader.Get());
        if (!shader->GetComputeFunction() || shader->GetVertexFunction() || shader->GetFragmentFunction())
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Compute pass requires a compute-only shader"};
        const auto &limits = device.GetLimits();
        const auto *direct = std::get_if<CmdDispatch>(&pass.dispatch);
        if (direct && (direct->x > limits.maxComputeWorkGroupCount[0] || direct->y > limits.maxComputeWorkGroupCount[1] ||
                       direct->z > limits.maxComputeWorkGroupCount[2]))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Compute dispatch exceeds device limits"};
        VulkanComputeStep step;
        if (direct) {
            step.groupsX = direct->x;
            step.groupsY = direct->y;
            step.groupsZ = direct->z;
        } else {
            const auto &arguments = std::get<ComputeIndirectDispatch>(pass.dispatch).arguments;
            step.indirect         = resources.buffers[arguments.buffer.index]->GetNativeHandle();
            step.indirectOffset   = arguments.offset;
        }
        step.layout   = shader->GetPipelineLayout();
        auto pipeline = device.GetFrameComputePipelineCache().Acquire(
            FrameComputePipelineKey{pass.shader, lease.context.deviceEpoch}, [&]() -> std::variant<FrameError, CounterPtr<ComputePipeline>> {
                CounterPtr<VulkanComputePipeline> created(new VulkanComputePipeline(device));
                if (!created->Init(ComputePipeline::Descriptor{shader})) {
                    if (created->GetCreateResult() != VK_SUCCESS)
                        return VulkanFrameError(created->GetCreateResult(), FrameErrorCode::COMPILE_FAILED);
                    return FrameError{FrameErrorCode::COMPILE_FAILED, "Compute pipeline creation failed"};
                }
                return CounterPtr<ComputePipeline>(created.Get());
            });
        if (const auto *error = std::get_if<FrameError>(&pipeline))
            return *error;
        step.pipeline.Reset(static_cast<VulkanComputePipeline *>(std::get<CounterPtr<ComputePipeline>>(pipeline).Get()));

        auto bindings = resources.ResolveBindings(context, lease, *shader, pass.groups);
        if (const auto *error = std::get_if<FrameError>(&bindings))
            return *error;
        auto resolved = std::get<VulkanFrameBindings>(std::move(bindings));
        step.sets     = std::move(resolved.sets);
        if (const auto error = resources.ShaderInputs(uses, step.before))
            return *error;
        return step;
    }
    std::variant<FrameError, VulkanCustomStep> VulkanGraphResources::Custom(const FrameCustomPass &pass, const FramePassResourceUses &uses)
    {
        VulkanCustomStep step;
        step.encoder = pass.encoder;
        if (const auto error = ShaderInputs(uses, step.before))
            return *error;
        for (const auto &use : uses.buffers)
            step.buffers.push_back(buffers[use.range.buffer.index]);
        for (const auto &use : uses.images)
            step.images.push_back(images[use.image.index]);
        return step;
    }
    void VulkanComputeStep::Encode(const VulkanDeviceFunctions &fn, VkCommandBuffer command, VkQueryPool pool, uint32_t querySlot) const noexcept
    {
        before.Encode(fn, command);
        const bool profiled = pool && querySlot != UINT32_MAX;
        if (profiled)
            fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot);
        fn.vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->GetNativeHandle());
        for (const auto &set : sets)
            fn.vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, set.set, 1, &set.descriptor,
                                       set.OffsetsCount(), set.OffsetsData());
        if (indirect != VK_NULL_HANDLE)
            fn.vkCmdDispatchIndirect(command, indirect, indirectOffset);
        else
            fn.vkCmdDispatch(command, groupsX, groupsY, groupsZ);
        if (profiled)
            fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot + 1);
    }
    FrameOperationResult VulkanCustomStep::Encode(const VulkanDeviceFunctions &fn,
                                                  VkCommandBuffer              command,
                                                  CommandBuffer               &rhi,
                                                  VkQueryPool                  pool,
                                                  uint32_t                     querySlot) const noexcept
    {
        before.Encode(fn, command);
        const bool profiled = pool && querySlot != UINT32_MAX;
        if (profiled)
            fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot);
        FrameCustomPassContext context{rhi, std::span<Image *const>(images), std::span<Buffer *const>(buffers)};
        auto                   result = encoder->Encode(context);
        if (profiled)
            fn.vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, querySlot + 1);
        return result;
    }
    void EncodeVulkanDraws(const VulkanDeviceFunctions &fn, VkCommandBuffer command, VkExtent2D extent, std::span<const VulkanDraw> draws) noexcept
    {
        VkViewport viewport{0.f, 0.f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.f, 1.f};
        fn.vkCmdSetViewport(command, 0, 1, &viewport);
        struct BoundSet {
            VkDescriptorSet descriptor   = VK_NULL_HANDLE;
            const uint32_t *offsetsData  = nullptr;
            size_t          offsetsCount = 0;
        };
        VkPipeline                            boundPipeline      = VK_NULL_HANDLE;
        VkPipelineLayout                      boundLayout        = VK_NULL_HANDLE;
        std::array<BoundSet, MAX_SHADER_SETS> boundSets{};
        bool                                  hasScissor         = false;
        VkRect2D                              boundScissor{};
        const VkBuffer                       *boundVertices      = nullptr;
        const VkDeviceSize                   *boundVertexOffsets = nullptr;
        size_t                                boundVertexCount   = 0;
        VkBuffer                              boundIndex         = VK_NULL_HANDLE;
        VkDeviceSize                          boundIndexOffset   = 0;
        VkIndexType                           boundIndexType     = VK_INDEX_TYPE_UINT32;
        for (const auto &draw : draws) {
            const auto pipeline = draw.pipeline->GetNativeHandle();
            if (pipeline != boundPipeline) {
                fn.vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                boundPipeline = pipeline;
            }
            if (!hasScissor || draw.scissor.offset.x != boundScissor.offset.x || draw.scissor.offset.y != boundScissor.offset.y ||
                draw.scissor.extent.width != boundScissor.extent.width || draw.scissor.extent.height != boundScissor.extent.height) {
                fn.vkCmdSetScissor(command, 0, 1, &draw.scissor);
                boundScissor = draw.scissor;
                hasScissor   = true;
            }
            if (draw.layout != boundLayout) {
                boundLayout = draw.layout;
                boundSets   = {};
            }
            for (const auto &set : draw.SetsSpan()) {
                const auto  offsetsCount = set.OffsetsCount();
                const auto *offsetsData  = set.OffsetsData();
                if (set.set < MAX_SHADER_SETS) {
                    auto &bound = boundSets[set.set];
                    if (bound.descriptor == set.descriptor && bound.offsetsCount == offsetsCount &&
                        (offsetsCount == 0 || std::memcmp(bound.offsetsData, offsetsData, offsetsCount * sizeof(uint32_t)) == 0))
                        continue;
                    bound = {set.descriptor, offsetsData, offsetsCount};
                }
                fn.vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, draw.layout, set.set, 1, &set.descriptor,
                                           offsetsCount, offsetsData);
            }
            if (draw.vertexCount != 0u) {
                const size_t count = draw.vertexCount;
                if (count != boundVertexCount ||
                    std::memcmp(boundVertices, draw.vertices.data(), count * sizeof(VkBuffer)) != 0 ||
                    std::memcmp(boundVertexOffsets, draw.vertexOffsets.data(), count * sizeof(VkDeviceSize)) != 0) {
                    fn.vkCmdBindVertexBuffers(command, 0, static_cast<uint32_t>(count), draw.vertices.data(), draw.vertexOffsets.data());
                    boundVertices      = draw.vertices.data();
                    boundVertexOffsets = draw.vertexOffsets.data();
                    boundVertexCount   = count;
                }
            }
            if (draw.index) {
                if (draw.index != boundIndex || draw.indexOffset != boundIndexOffset || draw.indexType != boundIndexType) {
                    fn.vkCmdBindIndexBuffer(command, draw.index, draw.indexOffset, draw.indexType);
                    boundIndex       = draw.index;
                    boundIndexOffset = draw.indexOffset;
                    boundIndexType   = draw.indexType;
                }
                if (draw.indirect != VK_NULL_HANDLE)
                    fn.vkCmdDrawIndexedIndirect(command, draw.indirect, draw.indirectOffset, draw.indirectDrawCount, draw.indirectStride);
                else
                    fn.vkCmdDrawIndexed(command, draw.indexed.indexCount, draw.indexed.instanceCount, draw.indexed.firstIndex,
                                        draw.indexed.vertexOffset, draw.indexed.firstInstance);
            } else if (draw.indirect != VK_NULL_HANDLE) {
                fn.vkCmdDrawIndirect(command, draw.indirect, draw.indirectOffset, draw.indirectDrawCount, draw.indirectStride);
            } else {
                fn.vkCmdDraw(command, draw.command.vertexCount, draw.command.instanceCount, draw.command.firstVertex, draw.command.firstInstance);
            }
        }
    }
} // namespace sky::aurora
