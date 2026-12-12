#pragma once

#include "VulkanFrameCompiler.h"
#include <VulkanBuffer.h>
#include <VulkanImage.h>
#include <VulkanPipelineState.h>
#include <algorithm>
#include <aurora/rdg/FrameBindings.h>
#include <common/FrameEncodingDispatcher.h>
#include <map>
#include <optional>
#include <tuple>

namespace sky::aurora {
    class VulkanShader;
    struct VulkanResourceAccess {
        VkPipelineStageFlags2 stage  = 0;
        VkAccessFlags2        access = 0;
    };
    struct VulkanBarriers {
        std::vector<VkBufferMemoryBarrier2> buffers;
        std::vector<VkImageMemoryBarrier2>  images;
        void                                Encode(const VulkanDeviceFunctions &, VkCommandBuffer) const noexcept;
    };
    struct VulkanTransferStep {
        VulkanBarriers    before;
        VkBuffer          source      = VK_NULL_HANDLE;
        VkBuffer          destination = VK_NULL_HANDLE;
        VkImage           image       = VK_NULL_HANDLE;
        VkBufferCopy      bufferRegion{};
        VkBufferImageCopy imageRegion{};
        uint32_t          profilePass = UINT32_MAX;
        void              Encode(const VulkanDeviceFunctions &, VkCommandBuffer, VkQueryPool = VK_NULL_HANDLE) const noexcept;
    };
    struct VulkanDescriptorSet {
        uint32_t              set        = 0;
        VkDescriptorSet       descriptor = VK_NULL_HANDLE;
        std::vector<uint32_t> offsets;
    };
    struct VulkanGraphImageView {
        explicit VulkanGraphImageView(VulkanDevice &device) : device(device)
        {
        }
        ~VulkanGraphImageView();
        VulkanDevice &device;
        VkImageView   view = VK_NULL_HANDLE;
    };
    struct VulkanFrameBindings {
        std::vector<VulkanDescriptorSet>                   sets;
        std::vector<std::shared_ptr<VulkanGraphImageView>> views;
    };
    struct VulkanDraw {
        CounterPtr<VulkanGraphicsPipeline>                 pipeline;
        CmdDrawLinear                                      command;
        VkRect2D                                           scissor{};
        std::vector<VkBuffer>                              vertices;
        std::vector<VkDeviceSize>                          vertexOffsets;
        VkBuffer                                           index       = VK_NULL_HANDLE;
        VkDeviceSize                                       indexOffset = 0;
        VkIndexType                                        indexType   = VK_INDEX_TYPE_UINT32;
        CmdDrawIndexed                                     indexed;
        VkBuffer                                           indirect          = VK_NULL_HANDLE;
        VkDeviceSize                                       indirectOffset    = 0;
        uint32_t                                           indirectDrawCount = 0;
        uint32_t                                           indirectStride    = 0;
        VkPipelineLayout                                   layout            = VK_NULL_HANDLE;
        std::vector<VulkanDescriptorSet>                   sets;
        std::vector<std::shared_ptr<VulkanGraphImageView>> views;
    };
    struct VulkanComputeStep {
        VulkanBarriers                                     before;
        CounterPtr<VulkanComputePipeline>                  pipeline;
        VkPipelineLayout                                   layout = VK_NULL_HANDLE;
        std::vector<VulkanDescriptorSet>                   sets;
        std::vector<std::shared_ptr<VulkanGraphImageView>> views;
        uint32_t                                           groupsX = 1, groupsY = 1, groupsZ = 1;
        VkBuffer                                           indirect       = VK_NULL_HANDLE;
        VkDeviceSize                                       indirectOffset = 0;
        void                                               Encode(const VulkanDeviceFunctions &, VkCommandBuffer) const noexcept;
    };
    struct VulkanCustomStep {
        VulkanBarriers                                before;
        std::shared_ptr<const FrameCustomPassEncoder> encoder;
        std::vector<Image *>                          images;
        std::vector<Buffer *>                         buffers;
        FrameOperationResult                          Encode(const VulkanDeviceFunctions &, VkCommandBuffer, CommandBuffer &) const noexcept;
    };
    class VulkanGraphResources;
    void EncodeVulkanDraws(const VulkanDeviceFunctions &, VkCommandBuffer, VkExtent2D, std::span<const VulkanDraw>) noexcept;
    std::variant<FrameError, std::vector<VulkanDraw>> ResolveVulkanDraws(VulkanDevice &,
                                                                         VulkanDeviceFrameContext &,
                                                                         const DeviceFrameLease &,
                                                                         VulkanGraphResources &,
                                                                         const FrameRasterPass &,
                                                                         VkExtent2D,
                                                                         PixelFormat,
                                                                         const SubpassInfo *);
    std::variant<FrameError, VulkanComputeStep>       ResolveVulkanCompute(VulkanDevice &,
                                                                           VulkanDeviceFrameContext &,
                                                                           const DeviceFrameLease &,
                                                                           VulkanGraphResources &,
                                                                           const FrameComputePass &,
                                                                           const FramePassResourceUses &);
    FrameError                                        VulkanFrameError(VkResult, FrameErrorCode) noexcept;

    // Allocation helpers and access tracking; each compiler decides scopes, transitions and command order.
    class VulkanGraphResources {
    public:
        VulkanGraphResources(VulkanDevice &device, const FrameGraphData &data, uint64_t epoch) : epoch(epoch), device(device), data(data)
        {
        }
        std::optional<FrameError>                    Resolve(const FrameGraphAnalysis &);
        std::variant<FrameError, VulkanTransferStep> Copy(const BufferCopyPass &, const FramePassResourceUses &);
        std::variant<FrameError, VulkanTransferStep> Copy(const BufferImageCopyPass &, const FramePassResourceUses &);
        std::variant<FrameError, VulkanCustomStep>   Custom(const FrameCustomPass &, const FramePassResourceUses &);
        std::optional<FrameError>                    RasterInputs(const FramePassResourceUses &, VulkanBarriers &);
        std::optional<FrameError>                    ShaderInputs(const FramePassResourceUses &, VulkanBarriers &);
        void                                         TransferInputs(const FramePassResourceUses &, VulkanBarriers &);
        std::variant<FrameError, VulkanFrameBindings>
        ResolveBindings(VulkanDeviceFrameContext &, const DeviceFrameLease &, VulkanShader &, const FrameBindingGroups &);
        std::variant<FrameError, RasterImageView> ResolveDeclaredView(const FrameImageBinding &, bool storage = false) const;
        // The range must already be normalized and validated against this image.
        std::variant<FrameError, std::shared_ptr<VulkanGraphImageView>> ImageView(uint32_t, const RasterImageView &);
        std::variant<FrameError, std::shared_ptr<VulkanGraphImageView>> AttachmentView(GraphImageHandle, const RasterAttachmentView &);
        void        ImageBarrier(uint32_t, ImageLayout target, VulkanBarriers &, const ImageSubRange &range = {});
        void        BufferBarrier(uint32_t, CopyBufferState target, VulkanBarriers &, VkPipelineStageFlags2 stages = 0, VkAccessFlags2 access = 0);
        void        Finish(const FrameGraphAnalysis &, VulkanBarriers &);
        ImageLayout GetImageState(uint32_t index, uint32_t subresource) const
        {
            return imageStates[bindings.imageBacking[index]][subresource];
        }
        void SetImageState(uint32_t index, uint32_t subresource, ImageLayout state)
        {
            imageStates[bindings.imageBacking[index]][subresource] = state;
        }
        FrameResourceBindings       bindings;
        std::vector<VulkanBuffer *> buffers;
        std::vector<VulkanImage *>  images;

    private:
        uint64_t                              epoch;
        VulkanDevice                         &device;
        const FrameGraphData                 &data;
        std::vector<VulkanResourceAccess>     bufferStates;
        std::vector<std::vector<ImageLayout>> imageStates;
        using ViewKey = std::tuple<uint32_t, ImageViewType, uint32_t, uint32_t, uint32_t, uint32_t>;
        std::map<ViewKey, std::shared_ptr<VulkanGraphImageView>>                        imageViews;
        std::map<const FrameBindingGroup *, VulkanFrameBindings, FrameBindingGroupLess> bindingGroups;
    };

    template <class StepVariant>
    std::optional<FrameError> LowerVulkanNonRasterPass(VulkanDevice                &device,
                                                       VulkanDeviceFrameContext    &context,
                                                       const DeviceFrameLease      &lease,
                                                       VulkanGraphResources        &resources,
                                                       const FramePassResourceUses &uses,
                                                       uint32_t                     passIndex,
                                                       const FrameGraphPass        &pass,
                                                       std::vector<StepVariant>    &steps)
    {
        if (const auto *copy = std::get_if<BufferCopyPass>(&pass)) {
            auto step = resources.Copy(*copy, uses);
            if (auto *error = std::get_if<FrameError>(&step))
                return std::move(*error);
            auto transfer        = std::move(std::get<VulkanTransferStep>(step));
            transfer.profilePass = copy->profileLabel.empty() ? UINT32_MAX : passIndex;
            steps.emplace_back(std::move(transfer));
            return {};
        }
        if (const auto *copy = std::get_if<BufferImageCopyPass>(&pass)) {
            auto step = resources.Copy(*copy, uses);
            if (auto *error = std::get_if<FrameError>(&step))
                return std::move(*error);
            steps.emplace_back(std::move(std::get<VulkanTransferStep>(step)));
            return {};
        }
        if (const auto *compute = std::get_if<FrameComputePass>(&pass)) {
            auto step = ResolveVulkanCompute(device, context, lease, resources, *compute, uses);
            if (auto *error = std::get_if<FrameError>(&step))
                return std::move(*error);
            steps.emplace_back(std::move(std::get<VulkanComputeStep>(step)));
            return {};
        }
        if (const auto *custom = std::get_if<FrameCustomPass>(&pass)) {
            auto step = resources.Custom(*custom, uses);
            if (auto *error = std::get_if<FrameError>(&step))
                return std::move(*error);
            steps.emplace_back(std::move(std::get<VulkanCustomStep>(step)));
            return {};
        }
        return FrameError{FrameErrorCode::INVALID_STATE, "Expected non-raster pass"};
    }

    inline std::vector<VulkanFragmentRange> PlanVulkanDrawChunks(VulkanCompiledFrame      &plan,
                                                                 std::span<const uint32_t> rasterDrawCounts,
                                                                 uint32_t                  workerCount,
                                                                 uint32_t                  maxRecordings)
    {
        std::vector<VulkanFragmentRange> ranges(rasterDrawCounts.size());
        if (workerCount <= 1 || maxRecordings <= 1 || rasterDrawCounts.empty())
            return ranges;

        // Only offload heavy passes to secondary CBs; small passes execute inline in the primary CB.
        std::vector<uint32_t> heavyPasses;
        uint64_t              heavyDraws = 0;
        for (uint32_t i = 0; i < rasterDrawCounts.size(); ++i) {
            if (rasterDrawCounts[i] >= kMinDrawsPerParallelChunk) {
                heavyPasses.push_back(i);
                heavyDraws += rasterDrawCounts[i];
            }
        }
        if (heavyPasses.empty())
            return ranges;

        if (heavyPasses.size() > maxRecordings) {
            std::stable_sort(heavyPasses.begin(), heavyPasses.end(),
                             [&](uint32_t a, uint32_t b) { return rasterDrawCounts[a] > rasterDrawCounts[b]; });
            heavyPasses.resize(maxRecordings);
            std::sort(heavyPasses.begin(), heavyPasses.end());
            heavyDraws = 0;
            for (uint32_t idx : heavyPasses)
                heavyDraws += rasterDrawCounts[idx];
        }

        const uint32_t totalBudget =
            std::min<uint32_t>(maxRecordings, std::max<uint32_t>(static_cast<uint32_t>(heavyPasses.size()), workerCount * 4));
        std::vector<uint32_t> passBudgets(heavyPasses.size(), 1u);
        uint32_t              extra = totalBudget - static_cast<uint32_t>(heavyPasses.size());
        for (size_t i = 0; i < heavyPasses.size() && extra > 0; ++i) {
            const uint32_t draws     = rasterDrawCounts[heavyPasses[i]];
            const uint32_t maxUseful = (draws + kMinDrawsPerParallelChunk - 1) / kMinDrawsPerParallelChunk;
            if (maxUseful <= 1)
                continue;
            const uint32_t share = std::max<uint32_t>(1u, static_cast<uint32_t>((uint64_t{extra} * draws + heavyDraws - 1) / heavyDraws));
            const uint32_t grant = std::min<uint32_t>({extra, share, maxUseful - 1});
            passBudgets[i] += grant;
            extra -= grant;
        }
        for (size_t i = 0; i < heavyPasses.size() && extra > 0; ++i) {
            const uint32_t draws     = rasterDrawCounts[heavyPasses[i]];
            const uint32_t maxUseful = (draws + kMinDrawsPerParallelChunk - 1) / kMinDrawsPerParallelChunk;
            if (passBudgets[i] < maxUseful) {
                const uint32_t grant = std::min<uint32_t>(extra, maxUseful - passBudgets[i]);
                passBudgets[i] += grant;
                extra -= grant;
            }
        }

        for (size_t i = 0; i < heavyPasses.size(); ++i) {
            const uint32_t passIndex    = heavyPasses[i];
            const uint32_t drawCount    = rasterDrawCounts[passIndex];
            const uint32_t chunkSize    = AdaptiveDrawChunkSize(drawCount, workerCount, passBudgets[i]);
            const uint32_t boundedChunk = std::max<uint32_t>(chunkSize, (drawCount + passBudgets[i] - 1) / passBudgets[i]);
            VulkanFragmentRange range{static_cast<uint32_t>(plan.encodeTasks.size()), 0};
            for (uint32_t firstDraw = 0; firstDraw < drawCount;) {
                const uint32_t count = std::min<uint32_t>(boundedChunk, drawCount - firstDraw);
                plan.encodeTasks.push_back({passIndex, firstDraw, count});
                firstDraw += count;
                ++range.count;
            }
            ranges[passIndex] = range;
        }

        if (plan.encodeTasks.size() <= 1) {
            plan.encodeTasks.clear();
            ranges.assign(rasterDrawCounts.size(), {});
        }
        return ranges;
    }
} // namespace sky::aurora
