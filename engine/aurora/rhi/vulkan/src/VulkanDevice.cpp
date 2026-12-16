//
// Created by blues on 2026/3/29.
//

#include <VulkanDevice.h>
#include <common/FrameTransientPool.h>

#include "VulkanDeviceCapabilities.h"
#include "rdg/VulkanFramebufferCache.h"
#include "rdg/VulkanRenderPassCache.h"
#include <VulkanCommandPool.h>
#include <VulkanConversion.h>
#include <VulkanFence.h>
#include <VulkanInstance.h>
#include <VulkanPipelineState.h>
#include <VulkanResourceGroup.h>
#include <VulkanSemaphore.h>
#include <VulkanSwapChain.h>
#include <core/logger/Logger.h>
#include <cstring>
#include <rdg/VulkanDeviceFrameContext.h>
#include <vector>

static const char *TAG                          = "AuroraVulkan";
static const char *PORTABILITY_SUBSET_EXTENSION = "VK_KHR_portability_subset";

namespace sky::aurora {

    VulkanDevice::VulkanDevice(VulkanInstance &inst)
        : renderPassCache(std::make_unique<VulkanRenderPassCache>(*this)),
          framebufferCache(std::make_unique<VulkanFramebufferCache>(*this)),
          instance(inst)
    {
    }

    void VulkanDevice::InvalidateImageFramebuffers(uint64_t imageId) noexcept
    {
        if (framebufferCache)
            framebufferCache->InvalidateImage(imageId);
    }

    VulkanDevice::~VulkanDevice()
    {
        WaitIdle();
        pipelineCache.Clear();
        computePipelineCache.Clear();
        if (framebufferCache)
            framebufferCache->Clear();
        transientPool.reset();
        framebufferCache.reset();
        renderPassCache.reset();
        for (auto &q : queues) {
            q.reset();
        }
        if (allocator != VK_NULL_HANDLE) {
            vmaDestroyAllocator(allocator);
            allocator = VK_NULL_HANDLE;
        }
        if (device != VK_NULL_HANDLE) {
            deviceFn.vkDestroyDevice(device, nullptr);
        }
    }

    bool VulkanDevice::OnInit(const DeviceInit &init)
    {
        transientPool = std::make_unique<FrameTransientPool>(
            *this, FrameTransientPoolLimits{.bytes = init.transientPoolBytes, .aliasingMode = init.transientAliasingMode});
        dynamicRenderingRequested = instance.GetConfig().dynamicRendering;
        gpu                       = instance.GetActiveGpu();
        if (gpu == VK_NULL_HANDLE) {
            LOG_E(TAG, "no physical device available");
            return false;
        }

        const auto &instFn = instance.GetInstanceFn();
        instFn.vkGetPhysicalDeviceProperties2(gpu, &gpuProperties);
        instFn.vkGetPhysicalDeviceMemoryProperties(gpu, &memoryProperties);
        const auto apiVersion = gpuProperties.properties.apiVersion;
        LOG_I(TAG, "physical device Vulkan API: %u.%u.%u", VK_API_VERSION_MAJOR(apiVersion), VK_API_VERSION_MINOR(apiVersion),
              VK_API_VERSION_PATCH(apiVersion));

        if (!CreateDevice()) {
            return false;
        }

        if (!CreateAllocator()) {
            return false;
        }

        cachedFormatPropsFn      = instFn.vkGetPhysicalDeviceFormatProperties;
        cachedProps2Fn           = instFn.vkGetPhysicalDeviceProperties2;
        cachedImageFormatPropsFn = instFn.vkGetPhysicalDeviceImageFormatProperties;
        {
            VkPhysicalDeviceDepthStencilResolveProperties resolve{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
            VkPhysicalDeviceProperties2                   props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &resolve};
            instFn.vkGetPhysicalDeviceProperties2(gpu, &props2);
            cachedDepthResolveModes = resolve.supportedDepthResolveModes;
        }
        for (uint32_t i = 0; i < static_cast<uint32_t>(PixelFormat::MAX); ++i)
            cachedFormatFeatures[i] = GetFormatFeatureFlags(static_cast<PixelFormat>(i));
        hasCachedCapabilities = true;

        LOG_I(TAG, "VkDevice created on GPU: %s", gpuProperties.properties.deviceName);
        return true;
    }

    void VulkanDevice::UpdateDeviceCaps()
    {
        capability.maxThreads       = std::max(std::thread::hardware_concurrency(), 1U);
        capability.anisotropyEnable = gpuFeatures.samplerAnisotropy == VK_TRUE;
        feature.multiDrawIndirect     = gpuFeatures.multiDrawIndirect == VK_TRUE;
        feature.firstInstanceIndirect = gpuFeatures.drawIndirectFirstInstance == VK_TRUE;

        capability.minUniformBufferOffsetAlignment = gpuProperties.properties.limits.minUniformBufferOffsetAlignment;
        capability.minStorageBufferOffsetAlignment = gpuProperties.properties.limits.minStorageBufferOffsetAlignment;

        // Vulkan NDC has +Y pointing down.
        capability.clipSpaceYDown              = true;
        capability.supportsTransientHeapAliasing = allocator != VK_NULL_HANDLE && deviceFn.vkCreateImage != nullptr &&
                                                   deviceFn.vkGetImageMemoryRequirements != nullptr && deviceFn.vkCreateBuffer != nullptr &&
                                                   deviceFn.vkDestroyBuffer != nullptr && deviceFn.vkGetBufferMemoryRequirements != nullptr;

        capability.isUMA                             = false;
        capability.supportsMemoryless                = false;
        capability.supportsDynamicRenderingLocalRead = dynamicRenderingLocalRead;
        const bool tileLocalRead                     = (!dynamicRenderingEnabled && renderPass2) || dynamicRenderingLocalRead;
        capability.supportsTileLocalRead             = tileLocalRead;
        capability.supportsDepthTileLocalRead        = tileLocalRead;
        capability.tileLocalReadRequiresAlignedSlots = false;
        feature.framebufferFetch                     = tileLocalRead;
        feature.frameBufferFetchDS                   = tileLocalRead;
        for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
            const auto flags = memoryProperties.memoryTypes[i].propertyFlags;
            if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
                (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                capability.isUMA = true;
            }
            if (flags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) {
                capability.supportsMemoryless = true;
            }
        }

        // tier2 bindless descriptor heap (VK_EXT_descriptor_heap) is not
        // implemented on Vulkan yet; keep the feature off explicitly so callers
        // can gate on GetFeature() instead of getting a silent nullptr.
        feature.descriptorHeap = false;

        LOG_I(TAG, "sampler anisotropy: %s", capability.anisotropyEnable ? "enabled" : "disabled");
        LOG_I(TAG, "isUMA: %s", capability.isUMA ? "yes" : "no");
    }

    std::string VulkanDevice::GetDeviceInfo() const
    {
        return gpuProperties.properties.deviceName;
    }

    DeviceMemoryInfo VulkanDevice::QueryMemoryInfo() const
    {
        DeviceMemoryInfo info{};
        info.isUnifiedMemory = gpuProperties.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        if (allocator == VK_NULL_HANDLE) {
            return info;
        }

        VmaBudget budgets[VK_MAX_MEMORY_HEAPS] = {};
        vmaGetHeapBudgets(allocator, budgets);

        uint64_t budget = 0;
        uint64_t usage  = 0;
        bool     native = false;
        for (uint32_t i = 0; i < memoryProperties.memoryHeapCount; ++i) {
            if ((memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0) {
                continue;
            }
            budget += static_cast<uint64_t>(budgets[i].budget);
            usage += static_cast<uint64_t>(budgets[i].usage);
        }
        if (budget == 0) {
            for (uint32_t i = 0; i < memoryProperties.memoryHeapCount; ++i) {
                if ((memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0) {
                    continue;
                }
                budget += static_cast<uint64_t>(memoryProperties.memoryHeaps[i].size);
            }
        } else {
            native = true;
        }
        if (budget == 0) {
            return info;
        }

        info.valid          = true;
        info.budgetBytes    = budget;
        info.usageBytes     = std::min(usage, budget);
        info.availableBytes = budget - info.usageBytes;
        info.source         = native ? MemoryBudgetSource::NATIVE_BUDGET : MemoryBudgetSource::HEAP_SIZE;
        return info;
    }

    void VulkanDevice::WaitIdle() const
    {
        if (device != VK_NULL_HANDLE) {
            deviceFn.vkDeviceWaitIdle(device);
        }
    }

    bool VulkanDevice::CreateDevice()
    {
        const auto &instFn = instance.GetInstanceFn();
        enabledExtensions.clear();

        uint32_t extensionCount = 0;
        instFn.vkEnumerateDeviceExtensionProperties(gpu, nullptr, &extensionCount, nullptr);
        std::vector<VkExtensionProperties> supportedExtensions(extensionCount);
        if (extensionCount > 0) {
            instFn.vkEnumerateDeviceExtensionProperties(gpu, nullptr, &extensionCount, supportedExtensions.data());
        }
        LOG_I(TAG, "device reports %u extensions", extensionCount);
        for (const auto &extension : supportedExtensions) {
            LOG_I(TAG, "device extension: %s (spec %u)", extension.extensionName, extension.specVersion);
        }
        VulkanDeviceNegotiation negotiated;
        if (const auto *error = NegotiateVulkanDevice(instFn.vkGetPhysicalDeviceFeatures2, gpu, gpuProperties.properties.apiVersion,
                                                      supportedExtensions, negotiated, instance.GetConfig())) {
            LOG_E(TAG, "%s", error);
            return false;
        }
        gpuFeatures               = negotiated.enabledCore;
        dynamicRenderingSupported = negotiated.dynamicRenderingSupported;
        dynamicRenderingEnabled   = negotiated.dynamicRendering;
        dynamicRenderingLocalRead = negotiated.dynamicRenderingLocalRead;
        renderPass2               = negotiated.renderPass2;
        storeOpNone               = negotiated.storeOpNone;
        enabledExtensions         = negotiated.extensions;

        // enumerate queue families
        uint32_t queueFamilyCount = 0;
        instFn.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &queueFamilyCount, nullptr);
        if (queueFamilyCount == 0) {
            LOG_E(TAG, "no queue family found");
            return false;
        }

        std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
        instFn.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &queueFamilyCount, queueFamilies.data());

        // find dedicated queue families
        graphicsQueueFamily = UINT32_MAX;
        computeQueueFamily  = UINT32_MAX;
        transferQueueFamily = UINT32_MAX;

        for (uint32_t i = 0; i < queueFamilyCount; ++i) {
            const auto &props = queueFamilies[i];
            LOG_I(TAG, "queue family %u: count=%u flags=0x%x", i, props.queueCount, props.queueFlags);

            if ((props.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 && graphicsQueueFamily == UINT32_MAX) {
                graphicsQueueFamily = i;
            }
            // prefer a dedicated compute queue (no graphics bit)
            if ((props.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 && (props.queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0 &&
                computeQueueFamily == UINT32_MAX) {
                computeQueueFamily = i;
            }
            // prefer a dedicated transfer queue (no graphics or compute bit)
            if ((props.queueFlags & VK_QUEUE_TRANSFER_BIT) != 0 && (props.queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0 &&
                (props.queueFlags & VK_QUEUE_COMPUTE_BIT) == 0 && transferQueueFamily == UINT32_MAX) {
                transferQueueFamily = i;
            }
        }

        // fallback: use graphics queue family for compute / transfer
        if (computeQueueFamily == UINT32_MAX) {
            computeQueueFamily = graphicsQueueFamily;
        }
        if (transferQueueFamily == UINT32_MAX) {
            transferQueueFamily = graphicsQueueFamily;
        }

        if (graphicsQueueFamily == UINT32_MAX) {
            LOG_E(TAG, "no graphics queue family found");
            return false;
        }

        // build unique queue create infos
        std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
        float                                queuePriority = 1.0f;

        auto addQueue = [&](uint32_t family) {
            for (const auto &info : queueCreateInfos) {
                if (info.queueFamilyIndex == family) {
                    return;
                }
            }
            VkDeviceQueueCreateInfo queueInfo = {};
            queueInfo.sType                   = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            queueInfo.queueFamilyIndex        = family;
            queueInfo.queueCount              = 1;
            queueInfo.pQueuePriorities        = &queuePriority;
            queueCreateInfos.push_back(queueInfo);
        };

        addQueue(graphicsQueueFamily);
        addQueue(computeQueueFamily);
        addQueue(transferQueueFamily);

        // device extensions
        if (!HasVulkanDeviceExtension(supportedExtensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            LOG_E(TAG, "Presentation requires VK_KHR_swapchain");
            return false;
        }
        enabledExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        if (HasVulkanDeviceExtension(supportedExtensions, PORTABILITY_SUBSET_EXTENSION)) {
            enabledExtensions.push_back(PORTABILITY_SUBSET_EXTENSION);
        }

        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
        swapchainMaintenance = NegotiateVulkanSwapchainMaintenance(instFn.vkGetPhysicalDeviceFeatures2, gpu, instance.HasSurfaceMaintenance(),
                                                                   supportedExtensions, maintenance, enabledExtensions);
        for (const char *extension : enabledExtensions)
            LOG_I(TAG, "enabled device extension: %s", extension);
        LOG_I(TAG, "enabled rendering paths: dynamic=%u render-pass2=%u", dynamicRenderingEnabled, renderPass2);

        if (swapchainMaintenance) {
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
            if (dynamicRenderingLocalRead)
                negotiated.localRead.pNext = &maintenance;
            else
#endif
            if (dynamicRenderingEnabled)
                negotiated.rendering.pNext = &maintenance;
            else
                negotiated.synchronization.pNext = &maintenance;
        }

        VkDeviceCreateInfo createInfo      = {};
        createInfo.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        createInfo.pNext                   = &negotiated.draw;
        createInfo.queueCreateInfoCount    = static_cast<uint32_t>(queueCreateInfos.size());
        createInfo.pQueueCreateInfos       = queueCreateInfos.data();
        createInfo.enabledExtensionCount   = static_cast<uint32_t>(enabledExtensions.size());
        createInfo.ppEnabledExtensionNames = enabledExtensions.data();
        createInfo.pEnabledFeatures        = &gpuFeatures;

        VkResult result = instFn.vkCreateDevice(gpu, &createInfo, nullptr, &device);
        if (result != VK_SUCCESS) {
            LOG_E(TAG, "failed to create VkDevice, error: %d", result);
            return false;
        }

        // Load device-level function pointers
        LoadDeviceFunctions(instFn.vkGetDeviceProcAddr, device, deviceFn, gpuProperties.properties.apiVersion, dynamicRenderingEnabled,
                            renderPass2, dynamicRenderingLocalRead);
        if (!HasVulkanRequiredFunctions(deviceFn, false, renderPass2)) {
            LOG_E(TAG, "enabled Vulkan features have missing device commands");
            return false;
        }

        if (dynamicRenderingEnabled && (!deviceFn.vkCmdBeginRendering || !deviceFn.vkCmdEndRendering)) {
            if (!renderPass2) {
                LOG_E(TAG, "dynamic rendering commands are missing and render-pass2 is unavailable");
                return false;
            }
            LOG_W(TAG, "dynamic rendering entry points are unavailable; using render passes");
            dynamicRenderingEnabled   = false;
            dynamicRenderingLocalRead = false;
        }
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
        if (dynamicRenderingLocalRead &&
            (!deviceFn.vkCmdSetRenderingAttachmentLocations || !deviceFn.vkCmdSetRenderingInputAttachmentIndices)) {
            LOG_W(TAG, "dynamic rendering local read entry points are unavailable; disabling local read");
            dynamicRenderingLocalRead = false;
        }
#endif
        LOG_I(TAG, "dynamic rendering: requested=%s supported=%s enabled=%s localRead=%s", dynamicRenderingRequested ? "yes" : "no",
              dynamicRenderingSupported ? "yes" : "no", dynamicRenderingEnabled ? "yes" : "no", dynamicRenderingLocalRead ? "yes" : "no");

        // retrieve queues
        VkQueue graphicsQueue = VK_NULL_HANDLE;
        VkQueue computeQueue  = VK_NULL_HANDLE;
        VkQueue transferQueue = VK_NULL_HANDLE;
        deviceFn.vkGetDeviceQueue(device, graphicsQueueFamily, 0, &graphicsQueue);
        deviceFn.vkGetDeviceQueue(device, computeQueueFamily, 0, &computeQueue);
        deviceFn.vkGetDeviceQueue(device, transferQueueFamily, 0, &transferQueue);

        queues[static_cast<size_t>(QueueType::GRAPHICS)] =
            std::make_unique<VulkanQueue>(*this, QueueType::GRAPHICS, graphicsQueue, graphicsQueueFamily);
        queues[static_cast<size_t>(QueueType::COMPUTE)] = std::make_unique<VulkanQueue>(*this, QueueType::COMPUTE, computeQueue, computeQueueFamily);
        queues[static_cast<size_t>(QueueType::TRANSFER)] =
            std::make_unique<VulkanQueue>(*this, QueueType::TRANSFER, transferQueue, transferQueueFamily);

        return true;
    }

    bool VulkanDevice::CreateAllocator()
    {
        VmaVulkanFunctions vulkanFunctions    = {};
        vulkanFunctions.vkGetInstanceProcAddr = instance.GetGlobalFn().vkGetInstanceProcAddr;
        vulkanFunctions.vkGetDeviceProcAddr   = instance.GetInstanceFn().vkGetDeviceProcAddr;

        VmaAllocatorCreateInfo allocatorCI = {};
        allocatorCI.physicalDevice         = gpu;
        allocatorCI.device                 = device;
        allocatorCI.instance               = instance.GetNativeHandle();
        allocatorCI.pVulkanFunctions       = &vulkanFunctions;
        allocatorCI.vulkanApiVersion       = gpuProperties.properties.apiVersion;
#if SKY_PLATFORM_ANDROID
        // Android's VMA build supports API versions through 1.3.
        allocatorCI.vulkanApiVersion = std::min(allocatorCI.vulkanApiVersion, VK_API_VERSION_1_3);
#endif

        const VkResult res = vmaCreateAllocator(&allocatorCI, &allocator);
        if (res != VK_SUCCESS) {
            LOG_E(TAG, "vmaCreateAllocator failed: %d", res);
            return false;
        }
        return true;
    }

    uint32_t VulkanDevice::GetQueueFamilyIndex(QueueType type) const
    {
        switch (type) {
        case QueueType::COMPUTE: return computeQueueFamily;
        case QueueType::TRANSFER: return transferQueueFamily;
        default: return graphicsQueueFamily;
        }
    }

    Queue *VulkanDevice::GetQueue(QueueType type)
    {
        return queues[static_cast<size_t>(type)].get();
    }

    CommandPool *VulkanDevice::CreateCommandPool(QueueType type)
    {
        auto *pool = new VulkanCommandPool(*this, GetQueueFamilyIndex(type));
        if (!pool->Init()) {
            delete pool;
            return nullptr;
        }
        return pool;
    }

    DeviceFrameContext *VulkanDevice::CreateFrameContext(const DeviceFrameContextInitInfo &info)
    {
        return BackendFrameContext::Create<VulkanDeviceFrameContext>(this, info);
    }

    DirectFrameContext *VulkanDevice::CreateDirectFrameContext(const DeviceFrameContextInitInfo &info)
    {
        return CreateRingDirectFrameContext(this, info);
    }

    Fence *VulkanDevice::CreateFence(const Fence::Descriptor &desc)
    {
        auto *fence = new VulkanFence(*this);
        if (!fence->Init(desc)) {
            delete fence;
            return nullptr;
        }
        return fence;
    }

    Semaphore *VulkanDevice::CreateSema(const Semaphore::Descriptor &desc)
    {
        auto *semaphore = new VulkanSemaphore(*this);
        if (!semaphore->Init(desc)) {
            delete semaphore;
            return nullptr;
        }
        return semaphore;
    }

    Buffer *VulkanDevice::CreateBuffer(const Buffer::Descriptor &desc)
    {
        auto *buf = new VulkanBuffer(*this);
        if (!buf->Init(desc)) {
            delete buf;
            return nullptr;
        }
        return buf;
    }

    Image *VulkanDevice::CreateImage(const Image::Descriptor &desc)
    {
        auto *img = new VulkanImage(*this);
        if (!img->Init(desc)) {
            delete img;
            return nullptr;
        }
        return img;
    }

    namespace {
        class VulkanTransientHeap final : public TransientMemoryHeap {
        public:
            VulkanTransientHeap(VulkanDevice      &dev,
                                TransientHeapClass cls,
                                VmaAllocation      alloc,
                                uint64_t           sz,
                                uint64_t           align,
                                uint32_t           memTypeBit)
                : device(dev), heapClass(cls), allocation(alloc), size(sz), alignment(align), memoryTypeBit(memTypeBit)
            {
            }
            ~VulkanTransientHeap() override
            {
                if (allocation != VK_NULL_HANDLE)
                    vmaFreeMemory(device.GetAllocator(), allocation);
            }
            Device *GetDevice() const noexcept override
            {
                return &device;
            }
            TransientHeapClass GetHeapClass() const noexcept override
            {
                return heapClass;
            }
            uint64_t GetSize() const noexcept override
            {
                return size;
            }
            uint64_t GetAlignment() const noexcept override
            {
                return alignment;
            }
            uint32_t GetMemoryTypeBits() const noexcept override
            {
                return memoryTypeBit;
            }
            VmaAllocation GetAllocation() const noexcept
            {
                return allocation;
            }

        private:
            VulkanDevice      &device;
            TransientHeapClass heapClass;
            VmaAllocation      allocation    = VK_NULL_HANDLE;
            uint64_t           size          = 0;
            uint64_t           alignment     = 0;
            uint32_t           memoryTypeBit = 0;
        };
    } // namespace

    TransientMemoryRequirements VulkanDevice::GetTransientBufferMemoryRequirements(const Buffer::Descriptor &desc) const
    {
        if (!capability.supportsTransientHeapAliasing || desc.memory != MemoryType::GPU_ONLY || !desc.size)
            return {};
        VkBufferCreateInfo bufferCI{};
        bufferCI.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferCI.size        = desc.size;
        bufferCI.usage       = FromBufferUsageFlags(desc.usage);
        bufferCI.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer temp        = VK_NULL_HANDLE;
        if (deviceFn.vkCreateBuffer(device, &bufferCI, nullptr, &temp) != VK_SUCCESS)
            return {};
        VkMemoryRequirements req{};
        deviceFn.vkGetBufferMemoryRequirements(device, temp, &req);
        deviceFn.vkDestroyBuffer(device, temp, nullptr);
        uint32_t deviceLocalMask = 0;
        for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
            if (memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                deviceLocalMask |= (1u << i);
        const uint32_t bits = (req.memoryTypeBits & deviceLocalMask) ? (req.memoryTypeBits & deviceLocalMask) : req.memoryTypeBits;
        return {req.size, std::max<uint64_t>(1, req.alignment), bits, req.size != 0 && bits != 0};
    }

    TransientMemoryRequirements VulkanDevice::GetTransientImageMemoryRequirements(const Image::Descriptor &desc) const
    {
        if (!capability.supportsTransientHeapAliasing || desc.memory != MemoryType::GPU_ONLY ||
            desc.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
            return {};
        const VkFormat vkFormat = FromPixelFormat(desc.format);
        if (vkFormat == VK_FORMAT_UNDEFINED)
            return {};
        VkImageCreateInfo imageCI{};
        imageCI.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageCI.flags         = VK_IMAGE_CREATE_ALIAS_BIT;
        imageCI.imageType     = FromImageType(desc.imageType);
        imageCI.format        = vkFormat;
        imageCI.extent        = {desc.extent.width, desc.extent.height, desc.extent.depth};
        imageCI.mipLevels     = desc.mipLevels;
        imageCI.arrayLayers   = desc.arrayLayers;
        imageCI.samples       = FromSampleCount(desc.samples);
        imageCI.tiling        = VK_IMAGE_TILING_OPTIMAL;
        imageCI.usage         = FromImageUsageFlags(desc.usage);
        imageCI.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
        imageCI.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (desc.viewUsage & ImageViewUsageFlagBit::CUBE_MAP_COMPATIBLE)
            imageCI.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        VkImage temp = VK_NULL_HANDLE;
        if (deviceFn.vkCreateImage(device, &imageCI, nullptr, &temp) != VK_SUCCESS)
            return {};
        VkMemoryRequirements req{};
        deviceFn.vkGetImageMemoryRequirements(device, temp, &req);
        deviceFn.vkDestroyImage(device, temp, nullptr);
        uint32_t deviceLocalMask = 0;
        for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
            if (memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                deviceLocalMask |= (1u << i);
        const uint32_t bits = (req.memoryTypeBits & deviceLocalMask) ? (req.memoryTypeBits & deviceLocalMask) : req.memoryTypeBits;
        return {req.size, std::max<uint64_t>(1, req.alignment), bits, req.size != 0 && bits != 0};
    }

    TransientMemoryHeap *
    VulkanDevice::CreateTransientHeap(TransientHeapClass heapClass, uint64_t size, uint64_t alignment, uint32_t memoryTypeBits)
    {
        if (!capability.supportsTransientHeapAliasing || !size || !memoryTypeBits)
            return nullptr;
        const uint64_t       align = std::max<uint64_t>(alignment, 64 * 1024);
        VkMemoryRequirements req{size, align, memoryTypeBits};
        VmaAllocationCreateInfo allocCI{};
        allocCI.flags          = VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT;
        allocCI.usage          = VMA_MEMORY_USAGE_GPU_ONLY;
        allocCI.memoryTypeBits = memoryTypeBits;
        VmaAllocation     alloc = VK_NULL_HANDLE;
        VmaAllocationInfo info{};
        const VkResult    res = vmaAllocateMemory(allocator, &req, &allocCI, &alloc, &info);
        if (res != VK_SUCCESS || alloc == VK_NULL_HANDLE) {
            LOG_E(TAG, "vmaAllocateMemory for transient heap failed: %d", res);
            return nullptr;
        }
        return new VulkanTransientHeap(*this, heapClass, alloc, size, align, 1u << info.memoryType);
    }

    Buffer *VulkanDevice::CreateAliasingBuffer(TransientMemoryHeap &heap, uint64_t offset, const Buffer::Descriptor &desc)
    {
        if (heap.GetDevice() != this)
            return nullptr;
        auto &vkHeap = static_cast<VulkanTransientHeap &>(heap);
        auto *buf    = new VulkanBuffer(*this);
        if (!buf->InitAliased(heap, vkHeap.GetAllocation(), offset, desc)) {
            delete buf;
            return nullptr;
        }
        return buf;
    }

    Image *VulkanDevice::CreateAliasingImage(TransientMemoryHeap &heap, uint64_t offset, const Image::Descriptor &desc)
    {
        if (heap.GetDevice() != this)
            return nullptr;
        auto &vkHeap = static_cast<VulkanTransientHeap &>(heap);
        auto *img    = new VulkanImage(*this);
        if (!img->InitAliased(heap, vkHeap.GetAllocation(), offset, desc)) {
            delete img;
            return nullptr;
        }
        return img;
    }

    bool VulkanDevice::SetTransientAliasingMode(TransientAliasingMode mode)
    {
        return transientPool && transientPool->SetAliasingMode(mode);
    }

    TransientAliasingMode VulkanDevice::GetTransientAliasingMode() const
    {
        return transientPool ? transientPool->GetAliasingMode() : TransientAliasingMode::OBJECT;
    }

    Sampler *VulkanDevice::CreateSampler(const Sampler::Descriptor &desc)
    {
        auto *smp = new VulkanSampler(*this);
        if (!smp->Init(desc)) {
            delete smp;
            return nullptr;
        }
        return smp;
    }

    ResourceGroup *VulkanDevice::CreateResourceGroup(const ResourceGroup::Descriptor &desc)
    {
        auto *group = new VulkanResourceGroup(*this);
        if (!group->Init(desc)) {
            delete group;
            return nullptr;
        }
        return group;
    }

    DescriptorHeap *VulkanDevice::CreateDescriptorHeap(const DescriptorHeap::Descriptor &desc)
    {
        (void)desc;
        return nullptr; // TODO: VK_EXT_descriptor_heap (aurora-resource-group tier2)
    }

    SwapChain *VulkanDevice::CreateSwapChain(const SwapChain::Descriptor &desc)
    {
        auto *sc = new VulkanSwapChain(*this);
        if (!sc->Init(desc)) {
            delete sc;
            return nullptr;
        }
        return sc;
    }

    ShaderFunction *VulkanDevice::CreateShaderFunction(const ShaderFunction::Descriptor &desc)
    {
        auto *fn = new VulkanShaderFunction(*this);
        if (!fn->Init(desc)) {
            delete fn;
            return nullptr;
        }
        return fn;
    }

    Shader *VulkanDevice::CreateShader(const Shader::Descriptor &desc)
    {
        auto *shader = new VulkanShader(*this);
        if (!shader->Init(desc)) {
            delete shader;
            return nullptr;
        }
        return shader;
    }

    GraphicsPipeline *VulkanDevice::CreatePipelineState(const GraphicsPipeline::Descriptor &desc)
    {
        auto *pipeline = new VulkanGraphicsPipeline(*this);
        if (!pipeline->Init(desc)) {
            delete pipeline;
            return nullptr;
        }
        return pipeline;
    }

    ComputePipeline *VulkanDevice::CreatePipelineState(const ComputePipeline::Descriptor &desc)
    {
        auto *pipeline = new VulkanComputePipeline(*this);
        if (!pipeline->Init(desc)) {
            delete pipeline;
            return nullptr;
        }
        return pipeline;
    }

    VkResolveModeFlags VulkanDevice::GetSupportedDepthResolveModes() const
    {
        const auto &instFn = instance.GetInstanceFn();
        if (hasCachedCapabilities && instFn.vkGetPhysicalDeviceProperties2 == cachedProps2Fn)
            return cachedDepthResolveModes;
        VkPhysicalDeviceDepthStencilResolveProperties resolve{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
        VkPhysicalDeviceProperties2                   props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &resolve};
        instFn.vkGetPhysicalDeviceProperties2(gpu, &props2);
        return resolve.supportedDepthResolveModes;
    }

    VkResult VulkanDevice::GetImageFormatProperties2D(VkFormat format, VkImageUsageFlags usage, VkImageFormatProperties &out) const
    {
        const auto &instFn = instance.GetInstanceFn();
        if (!hasCachedCapabilities || instFn.vkGetPhysicalDeviceImageFormatProperties != cachedImageFormatPropsFn) {
            return instFn.vkGetPhysicalDeviceImageFormatProperties(gpu, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &out);
        }
        const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(format)) << 32) | static_cast<uint64_t>(usage);
        {
            std::lock_guard lock(imageFormatCacheMutex);
            if (const auto found = imageFormatCache.find(key); found != imageFormatCache.end()) {
                out = found->second.second;
                return found->second.first;
            }
        }
        VkImageFormatProperties props{};
        const VkResult          status =
            instFn.vkGetPhysicalDeviceImageFormatProperties(gpu, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &props);
        if (status == VK_SUCCESS || status == VK_ERROR_FORMAT_NOT_SUPPORTED) {
            std::lock_guard lock(imageFormatCacheMutex);
            imageFormatCache.emplace(key, std::make_pair(status, props));
        }
        out = props;
        return status;
    }

    PixelFormatFeatureFlags VulkanDevice::GetFormatFeatureFlags(PixelFormat format) const
    {
        const auto index = static_cast<uint32_t>(format);
        if (hasCachedCapabilities && index < static_cast<uint32_t>(PixelFormat::MAX) &&
            instance.GetInstanceFn().vkGetPhysicalDeviceFormatProperties == cachedFormatPropsFn) {
            return cachedFormatFeatures[index];
        }
        VkFormatProperties props = {};
        instance.GetInstanceFn().vkGetPhysicalDeviceFormatProperties(gpu, FromPixelFormat(format), &props);

        const VkFormatFeatureFlags f = props.optimalTilingFeatures;
        PixelFormatFeatureFlags    result;

        if (f & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) {
            result |= PixelFormatFeatureFlagBit::COLOR;
        }
        if (f & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) {
            result |= PixelFormatFeatureFlagBit::BLEND;
        }
        if (f & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            result |= PixelFormatFeatureFlagBit::DEPTH_STENCIL;
        }
        if (f & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) {
            result |= PixelFormatFeatureFlagBit::SAMPLE;
        }
        if (f & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) {
            result |= PixelFormatFeatureFlagBit::SAMPLE_FILTER;
        }
        if (f & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) {
            result |= PixelFormatFeatureFlagBit::STORAGE;
        }
        if (f & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT) {
            result |= PixelFormatFeatureFlagBit::STORAGE_ATOMIC;
        }

        return result;
    }

    VulkanContext::VulkanContext(VulkanDevice &dev, QueueType type, VkCommandBufferLevel level) : device(dev)
    {
        pool = std::make_unique<VulkanCommandPool>(device, device.GetQueueFamilyIndex(type), level);
        pool->Init();
    }

    void VulkanContext::OnAttach(uint32_t /*threadIndex*/)
    {
    }

    void VulkanContext::OnDetach()
    {
        if (pool) {
            pool->Reset();
        }
    }

} // namespace sky::aurora
