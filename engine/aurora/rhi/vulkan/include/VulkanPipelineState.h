//
// Created by Zach Lee on 2026/4/1.
//

#pragma once

#include <aurora/rhi/PipelineState.h>
#include <array>
#include <vulkan/vulkan.h>

namespace sky::aurora {

    class VulkanDevice;

    // Render-pass compatibility is selected before graphics pipeline creation.
    struct SubpassInfo {
        VkRenderPass renderPass    = VK_NULL_HANDLE;
        uint32_t     subpass       = 0;
        uint64_t     cacheIdentity = 0;
    };

    // Dynamic rendering local read attachment location/input remapping (VK_KHR_dynamic_rendering_local_read).
    struct VulkanDynamicLocalReadInfo {
        std::array<uint32_t, MAX_COLOR_ATTACHMENTS> colorLocations{};
        std::array<uint32_t, MAX_COLOR_ATTACHMENTS> colorInputIndices{};
        uint32_t                                    colorAttachmentCount = 0;
        uint32_t                                    depthInputIndex      = VK_ATTACHMENT_UNUSED;
        bool                                        hasDepthInputIndex   = false;
        bool                                        enabled              = false;
    };

    class VulkanGraphicsPipeline : public GraphicsPipeline {
    public:
        explicit VulkanGraphicsPipeline(VulkanDevice &dev);
        ~VulkanGraphicsPipeline() override;

        // Dynamic rendering path (Vulkan 1.3+ / VK_KHR_dynamic_rendering + optional local read)
        bool Init(const Descriptor &desc, const VulkanDynamicLocalReadInfo *localRead = nullptr);

        // Legacy render pass path
        bool Init(const Descriptor &desc, const SubpassInfo &subpassInfo);

        VkPipeline GetNativeHandle() const
        {
            return pipeline;
        }
        VkPipelineLayout GetLayoutHandle() const
        {
            return layoutHandle;
        }
        VkResult GetCreateResult() const noexcept
        {
            return createResult;
        }

    private:
        bool BuildPipeline(const Descriptor &desc, const void *pNext, const SubpassInfo *subpassInfo);

        VulkanDevice    &device;
        VkPipeline       pipeline     = VK_NULL_HANDLE;
        VkPipelineLayout layoutHandle = VK_NULL_HANDLE;
        VkResult         createResult = VK_SUCCESS;
    };

    class VulkanComputePipeline : public ComputePipeline {
    public:
        explicit VulkanComputePipeline(VulkanDevice &dev);
        ~VulkanComputePipeline() override;

        bool Init(const Descriptor &desc);

        VkResult GetCreateResult() const noexcept
        {
            return createResult;
        }

        VkPipeline GetNativeHandle() const
        {
            return pipeline;
        }
        VkPipelineLayout GetLayoutHandle() const
        {
            return layoutHandle;
        }

    private:
        VulkanDevice    &device;
        VkPipeline       pipeline     = VK_NULL_HANDLE;
        VkPipelineLayout layoutHandle = VK_NULL_HANDLE;
        VkResult         createResult = VK_SUCCESS;
    };

} // namespace sky::aurora
