#pragma once

#include <common/FrameObjectCache.h>
#include <vulkan/vulkan.h>

namespace sky::aurora {
    class VulkanDevice;
    struct VulkanCachedRenderPass {
        explicit VulkanCachedRenderPass(VulkanDevice &device) : device(device)
        {
        }
        ~VulkanCachedRenderPass();
        VulkanDevice &device;
        VkRenderPass  handle   = VK_NULL_HANDLE;
        uint64_t      identity = 0;
    };
    struct VulkanRenderPassKey {
        std::vector<uint64_t> words;
        uint64_t              hash = 0;

        bool operator==(const VulkanRenderPassKey &other) const noexcept
        {
            return hash == other.hash && words == other.words;
        }
    };
    struct VulkanRenderPassKeyHash {
        size_t operator()(const VulkanRenderPassKey &key) const noexcept
        {
            return static_cast<size_t>(key.hash);
        }
    };
    class VulkanRenderPassCache final {
    public:
        explicit VulkanRenderPassCache(VulkanDevice &device) : device(device)
        {
        }
        std::variant<FrameError, std::shared_ptr<VulkanCachedRenderPass>> Acquire(const VkRenderPassCreateInfo2 &, uint64_t epoch);
        void                                                              Clear()
        {
            cache.Clear();
        }
        void Reset()
        {
            cache.Reset();
        }
        auto GetStats() const noexcept
        {
            return cache.GetStats();
        }

    private:
        VulkanDevice                                                                                           &device;
        FrameObjectCache<VulkanRenderPassKey, std::shared_ptr<VulkanCachedRenderPass>, VulkanRenderPassKeyHash> cache;
    };
} // namespace sky::aurora
