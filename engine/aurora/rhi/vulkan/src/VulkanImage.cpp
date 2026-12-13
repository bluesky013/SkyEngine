//
// Created on 2026/04/02.
//

#include <VulkanImage.h>

#include <VulkanConversion.h>
#include <VulkanDevice.h>
#include <VulkanInstance.h>
#include <core/logger/Logger.h>

static const char *TAG = "AuroraVulkan";

namespace sky::aurora {

    const Device *VulkanImage::GetDevice() const noexcept
    {
        return &device;
    }

    static VkImageAspectFlags InferImageAspectFlags(VkFormat format)
    {
        switch (format) {
        case VK_FORMAT_D16_UNORM:
        case VK_FORMAT_X8_D24_UNORM_PACK32:
        case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
        case VK_FORMAT_S8_UINT: return VK_IMAGE_ASPECT_STENCIL_BIT;
        case VK_FORMAT_D24_UNORM_S8_UINT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        default: return VK_IMAGE_ASPECT_COLOR_BIT;
        }
    }

    static VkImageViewType InferDefaultViewType(const Image::Descriptor &desc)
    {
        switch (desc.imageType) {
        case ImageType::IMAGE_1D: return desc.arrayLayers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        case ImageType::IMAGE_2D:
            if (desc.viewUsage & ImageViewUsageFlagBit::CUBE_MAP_COMPATIBLE) {
                return desc.arrayLayers > 6 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
            }
            return desc.arrayLayers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        case ImageType::IMAGE_3D: return VK_IMAGE_VIEW_TYPE_3D;
        default: return VK_IMAGE_VIEW_TYPE_2D;
        }
    }

    VulkanImage::VulkanImage(VulkanDevice &dev) : device(dev), mId(dev.AllocResourceId())
    {
    }

    VulkanImage::~VulkanImage()
    {
        // Invalidate framebuffers synchronously before destroying any VkImageView or VkImage.
        device.InvalidateImageFramebuffers(mId);
        {
            std::lock_guard lock(viewCacheMutex);
            for (const auto &[key, view] : cachedViews) {
                if (view != VK_NULL_HANDLE)
                    device.GetDeviceFn().vkDestroyImageView(device.GetNativeHandle(), view, nullptr);
            }
            cachedViews.clear();
        }
        if (defaultView != VK_NULL_HANDLE) {
            device.GetDeviceFn().vkDestroyImageView(device.GetNativeHandle(), defaultView, nullptr);
        }
        if (owned && image != VK_NULL_HANDLE && allocation != VK_NULL_HANDLE) {
            vmaDestroyImage(device.GetAllocator(), image, allocation);
        } else if (owned && image != VK_NULL_HANDLE) {
            device.GetDeviceFn().vkDestroyImage(device.GetNativeHandle(), image, nullptr);
        }
        owningHeap = {};
    }

    VkResult VulkanImage::GetOrCreateView(const VulkanImageViewKey &key, VkImageView &outView)
    {
        if (defaultView != VK_NULL_HANDLE && key == defaultViewKey) {
            outView = defaultView;
            return VK_SUCCESS;
        }
        std::lock_guard lock(viewCacheMutex);
        for (const auto &[existingKey, view] : cachedViews) {
            if (existingKey == key) {
                outView = view;
                return VK_SUCCESS;
            }
        }
        VkImageViewCreateInfo viewCI           = {};
        viewCI.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewCI.image                           = image;
        viewCI.viewType                        = key.viewType;
        viewCI.format                          = vkFormat;
        viewCI.subresourceRange.aspectMask     = key.aspectMask;
        viewCI.subresourceRange.baseMipLevel   = key.baseMip;
        viewCI.subresourceRange.levelCount     = key.mipCount;
        viewCI.subresourceRange.baseArrayLayer = key.baseLayer;
        viewCI.subresourceRange.layerCount     = key.layerCount;
        VkImageView created                    = VK_NULL_HANDLE;
        const auto  status                     = device.GetDeviceFn().vkCreateImageView(device.GetNativeHandle(), &viewCI, nullptr, &created);
        if (status != VK_SUCCESS)
            return status;
        cachedViews.emplace_back(key, created);
        outView = created;
        return VK_SUCCESS;
    }

    bool VulkanImage::Init(const Descriptor &desc)
    {
        descriptor = desc;
#if SKY_ENABLE_RESOURCE_NAME
        descriptor.name = nullptr;
#endif
        pixelFormat = desc.format;
        vkFormat    = FromPixelFormat(desc.format);
        if (vkFormat == VK_FORMAT_UNDEFINED) {
            LOG_E(TAG, "unsupported pixel format for image");
            return false;
        }

        VkImageCreateInfo imageCI = {};
        imageCI.sType             = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageCI.imageType         = FromImageType(desc.imageType);
        imageCI.format            = vkFormat;
        imageCI.extent.width      = desc.extent.width;
        imageCI.extent.height     = desc.extent.height;
        imageCI.extent.depth      = desc.extent.depth;
        imageCI.mipLevels         = desc.mipLevels;
        imageCI.arrayLayers       = desc.arrayLayers;
        imageCI.samples           = FromSampleCount(desc.samples);
        imageCI.tiling            = VK_IMAGE_TILING_OPTIMAL;
        imageCI.usage             = FromImageUsageFlags(desc.usage);
        imageCI.sharingMode       = VK_SHARING_MODE_EXCLUSIVE;
        imageCI.initialLayout     = VK_IMAGE_LAYOUT_UNDEFINED;

        if (desc.viewUsage & ImageViewUsageFlagBit::CUBE_MAP_COMPATIBLE) {
            imageCI.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        }

        VmaAllocationCreateInfo allocCI = {};
        if ((desc.usage & ImageUsageFlagBit::TRANSIENT) && desc.memory == MemoryType::GPU_ONLY &&
            !device.GetCapability().supportsMemoryless) {
            allocCI.usage = VMA_MEMORY_USAGE_GPU_ONLY;
            imageCI.usage &= ~VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
        } else {
            allocCI.usage = FromMemoryType(desc.memory, desc.usage);
        }

        VkResult res = vmaCreateImage(device.GetAllocator(), &imageCI, &allocCI, &image, &allocation, nullptr);
        if (res != VK_SUCCESS) {
            // fallback: GPU_LAZILY_ALLOCATED may not be supported
            if (allocCI.usage == VMA_MEMORY_USAGE_GPU_LAZILY_ALLOCATED) {
                LOG_W(TAG, "memoryless not supported, falling back to GPU_ONLY");
                allocCI.usage = VMA_MEMORY_USAGE_GPU_ONLY;
                imageCI.usage &= ~VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
                res = vmaCreateImage(device.GetAllocator(), &imageCI, &allocCI, &image, &allocation, nullptr);
            }
            if (res != VK_SUCCESS) {
                LOG_E(TAG, "vmaCreateImage failed: %d", res);
                return false;
            }
        }

#if SKY_ENABLE_RESOURCE_NAME
        if (desc.name != nullptr) {
            const auto &instanceFn = device.GetVulkanInstance().GetInstanceFn();
            if (instanceFn.vkSetDebugUtilsObjectNameEXT != nullptr) {
                VkDebugUtilsObjectNameInfoEXT nameInfo = {};
                nameInfo.sType                         = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
                nameInfo.objectType                    = VK_OBJECT_TYPE_IMAGE;
                nameInfo.objectHandle                  = reinterpret_cast<uint64_t>(image);
                nameInfo.pObjectName                   = desc.name;
                instanceFn.vkSetDebugUtilsObjectNameEXT(device.GetNativeHandle(), &nameInfo);
            }
        }
#endif

        owned                = true;
        const auto viewUsage = ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::STORAGE | ImageUsageFlagBit::RENDER_TARGET |
                               ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::INPUT_ATTACHMENT;
        if (!(desc.usage & viewUsage))
            return true;
        return CreateDefaultView(desc);
    }

    bool VulkanImage::InitAliased(TransientMemoryHeap &heap, VmaAllocation heapAllocation, uint64_t offset, const Descriptor &desc)
    {
        descriptor = desc;
#if SKY_ENABLE_RESOURCE_NAME
        descriptor.name = nullptr;
#endif
        pixelFormat = desc.format;
        vkFormat    = FromPixelFormat(desc.format);
        if (vkFormat == VK_FORMAT_UNDEFINED || heapAllocation == VK_NULL_HANDLE) {
            LOG_E(TAG, "invalid aliased image format or heap allocation");
            return false;
        }

        VkImageCreateInfo imageCI = {};
        imageCI.sType             = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageCI.flags             = VK_IMAGE_CREATE_ALIAS_BIT;
        imageCI.imageType         = FromImageType(desc.imageType);
        imageCI.format            = vkFormat;
        imageCI.extent.width      = desc.extent.width;
        imageCI.extent.height     = desc.extent.height;
        imageCI.extent.depth      = desc.extent.depth;
        imageCI.mipLevels         = desc.mipLevels;
        imageCI.arrayLayers       = desc.arrayLayers;
        imageCI.samples           = FromSampleCount(desc.samples);
        imageCI.tiling            = VK_IMAGE_TILING_OPTIMAL;
        imageCI.usage             = FromImageUsageFlags(desc.usage);
        imageCI.sharingMode       = VK_SHARING_MODE_EXCLUSIVE;
        imageCI.initialLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
        if (desc.viewUsage & ImageViewUsageFlagBit::CUBE_MAP_COMPATIBLE) {
            imageCI.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        }

        const VkResult res = vmaCreateAliasingImage2(device.GetAllocator(), heapAllocation, offset, &imageCI, &image);
        if (res != VK_SUCCESS) {
            LOG_E(TAG, "vmaCreateAliasingImage2 failed: %d", res);
            return false;
        }

        owningHeap           = &heap;
        allocation           = VK_NULL_HANDLE;
        owned                = true;
        const auto viewUsage = ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::STORAGE | ImageUsageFlagBit::RENDER_TARGET |
                               ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::INPUT_ATTACHMENT;
        if (!(desc.usage & viewUsage))
            return true;
        return CreateDefaultView(desc);
    }

    void VulkanImage::InitFromSwapChain(VkImage swapImage, VkFormat fmt, PixelFormat pixFmt, const Extent3D &ext)
    {
        descriptor.format = pixFmt;
        descriptor.extent = ext;
        descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_DST;
        image       = swapImage;
        vkFormat    = fmt;
        pixelFormat = pixFmt;
        owned       = false;
        if (!CreateSwapChainDefaultView()) {
            LOG_E(TAG, "failed to create default image view for swapchain image");
        }
    }

    bool VulkanImage::CreateDefaultView(const Descriptor &desc)
    {
        VkImageViewCreateInfo viewCI           = {};
        viewCI.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewCI.image                           = image;
        viewCI.viewType                        = InferDefaultViewType(desc);
        viewCI.format                          = vkFormat;
        viewCI.subresourceRange.aspectMask     = InferImageAspectFlags(vkFormat);
        viewCI.subresourceRange.baseMipLevel   = 0;
        viewCI.subresourceRange.levelCount     = desc.mipLevels;
        viewCI.subresourceRange.baseArrayLayer = 0;
        viewCI.subresourceRange.layerCount     = desc.arrayLayers;

        const VkResult result = device.GetDeviceFn().vkCreateImageView(device.GetNativeHandle(), &viewCI, nullptr, &defaultView);
        if (result != VK_SUCCESS) {
            LOG_E(TAG, "failed to create default VkImageView, error: %d", result);
            return false;
        }
        defaultViewKey = {viewCI.viewType, viewCI.subresourceRange.aspectMask, 0, desc.mipLevels, 0, desc.arrayLayers};
        return true;
    }

    bool VulkanImage::CreateSwapChainDefaultView()
    {
        VkImageViewCreateInfo viewCI           = {};
        viewCI.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewCI.image                           = image;
        viewCI.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
        viewCI.format                          = vkFormat;
        viewCI.subresourceRange.aspectMask     = InferImageAspectFlags(vkFormat);
        viewCI.subresourceRange.baseMipLevel   = 0;
        viewCI.subresourceRange.levelCount     = 1;
        viewCI.subresourceRange.baseArrayLayer = 0;
        viewCI.subresourceRange.layerCount     = 1;

        const VkResult result = device.GetDeviceFn().vkCreateImageView(device.GetNativeHandle(), &viewCI, nullptr, &defaultView);
        if (result != VK_SUCCESS) {
            LOG_E(TAG, "failed to create swapchain VkImageView, error: %d", result);
            return false;
        }
        defaultViewKey = {VK_IMAGE_VIEW_TYPE_2D, viewCI.subresourceRange.aspectMask, 0, 1, 0, 1};
        return true;
    }

} // namespace sky::aurora
