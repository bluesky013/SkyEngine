//
// Created on 2026/04/02.
//

#pragma once

#include <aurora/rhi/Device.h>
#include <aurora/rhi/Image.h>
#include <mutex>
#include <utility>
#include <vector>
#include <vk_mem_alloc.h>

namespace sky::aurora {

    class VulkanDevice;

    struct VulkanImageViewKey {
        VkImageViewType    viewType   = VK_IMAGE_VIEW_TYPE_2D;
        VkImageAspectFlags aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        uint32_t           baseMip    = 0;
        uint32_t           mipCount   = 1;
        uint32_t           baseLayer  = 0;
        uint32_t           layerCount = 1;

        bool operator==(const VulkanImageViewKey &) const noexcept = default;
    };

    class VulkanImage : public Image {
    public:
        explicit VulkanImage(VulkanDevice &dev);
        ~VulkanImage() override;

        bool Init(const Descriptor &desc);
        bool InitAliased(TransientMemoryHeap &heap, VmaAllocation heapAllocation, uint64_t offset, const Descriptor &desc);

        // Adopt an externally-owned image (e.g. swapchain image). Not destroyed on cleanup.
        void InitFromSwapChain(VkImage swapImage, VkFormat fmt, PixelFormat pixFmt, const Extent3D &ext);

        VkImage GetNativeHandle() const
        {
            return image;
        }
        VkImageView GetDefaultView() const
        {
            return defaultView;
        }
        VkResult GetOrCreateView(const VulkanImageViewKey &key, VkImageView &outView);
        size_t   GetCachedViewCount() const noexcept
        {
            std::lock_guard lock(viewCacheMutex);
            return cachedViews.size();
        }
        VkFormat GetVkFormat() const
        {
            return vkFormat;
        }
        PixelFormat GetPixelFormat() const
        {
            return pixelFormat;
        }

        uint64_t GetId() const
        {
            return mId;
        }
        uint64_t GetMipLayerCount() const noexcept override
        {
            return uint64_t(descriptor.mipLevels) * descriptor.arrayLayers;
        }
        const Descriptor &GetDescriptor() const noexcept override
        {
            return descriptor;
        }
        const Device *GetDevice() const noexcept override;
        bool          IsOwned() const noexcept
        {
            return owned;
        }

    private:
        bool CreateDefaultView(const Descriptor &desc);
        bool CreateSwapChainDefaultView();

        VulkanDevice &device;
        Descriptor    descriptor;
        VkImage                                              image       = VK_NULL_HANDLE;
        VkImageView                                          defaultView = VK_NULL_HANDLE;
        VulkanImageViewKey                                   defaultViewKey{};
        mutable std::mutex                                   viewCacheMutex;
        std::vector<std::pair<VulkanImageViewKey, VkImageView>> cachedViews;
        VmaAllocation                                        allocation = VK_NULL_HANDLE;
        TransientMemoryHeapPtr                               owningHeap;
        VkFormat      vkFormat    = VK_FORMAT_UNDEFINED;
        PixelFormat   pixelFormat = PixelFormat::UNDEFINED;
        bool          owned       = true;
        uint64_t      mId         = 0;
    };

} // namespace sky::aurora
