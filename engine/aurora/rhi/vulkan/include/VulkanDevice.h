//
// Created by blues on 2026/3/29.
//

#pragma once

#include <VulkanBuffer.h>
#include <VulkanCommandPool.h>
#include <VulkanFunctions.h>
#include <VulkanImage.h>
#include <VulkanQueue.h>
#include <VulkanSampler.h>
#include <VulkanShader.h>
#include <aurora/rhi/Device.h>
#include <common/FrameObjectCache.h>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <vk_mem_alloc.h>

namespace sky::aurora {
    class FrameTransientPool;
    class VulkanFramebufferCache;
    class VulkanRenderPassCache;

    class VulkanDevice;
    class VulkanInstance;

    struct VulkanContext : ThreadContext {
        VulkanContext(VulkanDevice &dev, QueueType type, VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY);

        void OnAttach(uint32_t threadIndex) override;
        void OnDetach() override;

        VulkanDevice                      &device;
        std::unique_ptr<VulkanCommandPool> pool; // by QueueType
    };

    class VulkanDevice : public Device {
    public:
        explicit VulkanDevice(VulkanInstance &inst);
        ~VulkanDevice() override;

        Fence     *CreateFence(const Fence::Descriptor &desc) override;
        Semaphore *CreateSema(const Semaphore::Descriptor &desc) override;

        Buffer         *CreateBuffer(const Buffer::Descriptor &desc) override;
        Image          *CreateImage(const Image::Descriptor &desc) override;
        Sampler        *CreateSampler(const Sampler::Descriptor &desc) override;
        ResourceGroup  *CreateResourceGroup(const ResourceGroup::Descriptor &desc) override;
        DescriptorHeap *CreateDescriptorHeap(const DescriptorHeap::Descriptor &desc) override;
        SwapChain      *CreateSwapChain(const SwapChain::Descriptor &desc) override;

        ShaderFunction   *CreateShaderFunction(const ShaderFunction::Descriptor &desc) override;
        Shader           *CreateShader(const Shader::Descriptor &desc) override;
        GraphicsPipeline *CreatePipelineState(const GraphicsPipeline::Descriptor &desc) override;
        ComputePipeline  *CreatePipelineState(const ComputePipeline::Descriptor &desc) override;

        PixelFormatFeatureFlags GetFormatFeatureFlags(PixelFormat format) const override;
        DeviceMemoryInfo        QueryMemoryInfo() const override;

        DeviceFrameContext *CreateFrameContext(const DeviceFrameContextInitInfo &info) override;
        DirectFrameContext *CreateDirectFrameContext(const DeviceFrameContextInitInfo &info) override;

        TransientMemoryRequirements GetTransientBufferMemoryRequirements(const Buffer::Descriptor &desc) const override;
        TransientMemoryRequirements GetTransientImageMemoryRequirements(const Image::Descriptor &desc) const override;
        TransientMemoryHeap        *CreateTransientHeap(TransientHeapClass heapClass, uint64_t size, uint64_t alignment, uint32_t memoryTypeBits) override;
        Buffer                     *CreateAliasingBuffer(TransientMemoryHeap &heap, uint64_t offset, const Buffer::Descriptor &desc) override;
        Image                      *CreateAliasingImage(TransientMemoryHeap &heap, uint64_t offset, const Image::Descriptor &desc) override;
        bool                        SetTransientAliasingMode(TransientAliasingMode mode) override;
        TransientAliasingMode       GetTransientAliasingMode() const override;

        Queue       *GetQueue(QueueType type) override;
        CommandPool *CreateCommandPool(QueueType type) override;

        VkDevice GetNativeHandle() const
        {
            return device;
        }
        VkPhysicalDevice GetGpuHandle() const
        {
            return gpu;
        }
        VmaAllocator GetAllocator() const
        {
            return allocator;
        }
        const VulkanDeviceFunctions &GetDeviceFn() const
        {
            return deviceFn;
        }
        const VkPhysicalDeviceMemoryProperties &GetMemoryProperties() const
        {
            return memoryProperties;
        }
        const VkPhysicalDeviceLimits &GetLimits() const noexcept
        {
            return gpuProperties.properties.limits;
        }
        VulkanInstance &GetVulkanInstance() const
        {
            return instance;
        }

        uint32_t GetQueueFamilyIndex(QueueType type) const;

        // monotonic resource id for cached-content identity (never reused)
        uint64_t AllocResourceId()
        {
            return mNextResourceId.fetch_add(1);
        }

        FrameTransientPool &GetTransientPool() noexcept
        {
            return *transientPool;
        }
        FramePipelineCache &GetFramePipelineCache() noexcept
        {
            return pipelineCache;
        }
        FrameComputePipelineCache &GetFrameComputePipelineCache() noexcept
        {
            return computePipelineCache;
        }
        VulkanRenderPassCache &GetRenderPassCache() noexcept
        {
            return *renderPassCache;
        }
        VulkanFramebufferCache &GetFramebufferCache() noexcept
        {
            return *framebufferCache;
        }
        void InvalidateImageFramebuffers(uint64_t imageId) noexcept;
        bool HasIndependentBlend() const noexcept
        {
            return gpuFeatures.independentBlend == VK_TRUE;
        }
        bool HasStoreOpNone() const noexcept
        {
            return storeOpNone;
        }

        bool HasSwapchainMaintenance() const noexcept
        {
            return swapchainMaintenance;
        }
        bool IsDynamicRenderingRequested() const noexcept
        {
            return dynamicRenderingRequested;
        }
        bool IsDynamicRenderingSupported() const noexcept
        {
            return dynamicRenderingSupported;
        }
        // Reports the usable rendering path, including device dispatch availability.
        bool IsDynamicRenderingEnabled() const noexcept
        {
            return dynamicRenderingEnabled;
        }
        bool HasDynamicRenderingLocalRead() const noexcept
        {
            return dynamicRenderingLocalRead;
        }
        VkResolveModeFlags GetSupportedDepthResolveModes() const;
        VkResult           GetImageFormatProperties2D(VkFormat format, VkImageUsageFlags usage, VkImageFormatProperties &out) const;

    private:
        bool                                   dynamicRenderingRequested = false;
        bool                                   dynamicRenderingSupported = false;
        bool                                   dynamicRenderingEnabled   = false;
        bool                                   dynamicRenderingLocalRead = false;
        bool                                   swapchainMaintenance      = false;
        bool                                   renderPass2               = false;
        bool                                   storeOpNone               = false;
        std::unique_ptr<FrameTransientPool>     transientPool;
        FramePipelineCache                      pipelineCache;
        FrameComputePipelineCache               computePipelineCache;
        std::unique_ptr<VulkanRenderPassCache>  renderPassCache;
        std::unique_ptr<VulkanFramebufferCache> framebufferCache;
        bool                                   OnInit(const DeviceInit &init) override;
        void                                   UpdateDeviceCaps() override;
        std::string                            GetDeviceInfo() const override;
        API                                    GetAPI() const override
        {
            return API::VULKAN;
        }
        void WaitIdle() const override;

        bool CreateDevice();
        bool CreateAllocator();

        VulkanInstance &instance;

        VkPhysicalDevice      gpu       = VK_NULL_HANDLE;
        VkDevice              device    = VK_NULL_HANDLE;
        VmaAllocator          allocator = VK_NULL_HANDLE;
        VulkanDeviceFunctions deviceFn  = {};

        std::array<std::unique_ptr<VulkanQueue>, 3> queues; // by QueueType

        uint32_t graphicsQueueFamily = 0;
        uint32_t computeQueueFamily  = 0;
        uint32_t transferQueueFamily = 0;

        VkPhysicalDeviceProperties2 gpuProperties = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};

        VkPhysicalDeviceFeatures gpuFeatures = {};

        // Cached immutable device capabilities; bypassed automatically if a test hooks instance functions.
        std::array<PixelFormatFeatureFlags, static_cast<size_t>(PixelFormat::MAX)>         cachedFormatFeatures{};
        PFN_vkGetPhysicalDeviceFormatProperties                                            cachedFormatPropsFn      = nullptr;
        PFN_vkGetPhysicalDeviceProperties2                                                 cachedProps2Fn           = nullptr;
        PFN_vkGetPhysicalDeviceImageFormatProperties                                       cachedImageFormatPropsFn = nullptr;
        VkResolveModeFlags                                                                 cachedDepthResolveModes  = 0;
        bool                                                                               hasCachedCapabilities    = false;
        mutable std::mutex                                                                 imageFormatCacheMutex;
        mutable std::unordered_map<uint64_t, std::pair<VkResult, VkImageFormatProperties>> imageFormatCache;

        // memory properties
        VkPhysicalDeviceMemoryProperties memoryProperties = {};

        std::atomic<uint64_t> mNextResourceId{1};

        std::vector<const char *> enabledExtensions;
    };

} // namespace sky::aurora
