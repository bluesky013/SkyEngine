#pragma once

#include "VulkanRenderPassCache.h"
#include <VulkanImage.h>
#include <array>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky::aurora {
    class VulkanDevice;

    constexpr uint32_t MAX_VULKAN_RENDER_PASS_ATTACHMENTS = MAX_COLOR_ATTACHMENTS * 2 + 2;

    struct VulkanCachedFramebuffer {
        VulkanCachedFramebuffer(VulkanDevice &device, std::shared_ptr<VulkanCachedRenderPass> pass, VkFramebuffer fb)
            : device(device), renderPass(std::move(pass)), handle(fb)
        {
        }
        ~VulkanCachedFramebuffer();

        VulkanDevice                           &device;
        std::shared_ptr<VulkanCachedRenderPass> renderPass;
        VkFramebuffer                           handle = VK_NULL_HANDLE;
    };

    struct VulkanFramebufferAttachmentKey {
        uint64_t           imageId = 0;
        VulkanImageViewKey view{};

        bool operator==(const VulkanFramebufferAttachmentKey &) const noexcept = default;
    };

    struct VulkanFramebufferKey {
        uint64_t                                                                    epoch              = 0;
        uint64_t                                                                    renderPassIdentity = 0;
        VkRenderPass                                                                renderPassHandle   = VK_NULL_HANDLE;
        uint32_t                                                                    width              = 0;
        uint32_t                                                                    height             = 0;
        uint32_t                                                                    layers             = 1;
        uint32_t                                                                    attachmentCount    = 0;
        std::array<VulkanFramebufferAttachmentKey, MAX_VULKAN_RENDER_PASS_ATTACHMENTS> attachments{};
        uint64_t                                                                    hash = 0;

        void FinalizeHash() noexcept;
        bool operator==(const VulkanFramebufferKey &other) const noexcept;
    };

    struct VulkanFramebufferKeyHash {
        size_t operator()(const VulkanFramebufferKey &key) const noexcept
        {
            return static_cast<size_t>(key.hash);
        }
    };

    class VulkanFramebufferCache final {
    public:
        struct Stats {
            uint64_t hits          = 0;
            uint64_t misses        = 0;
            uint64_t evictions     = 0;
            uint64_t invalidations = 0;
            size_t   entries       = 0;
        };

        explicit VulkanFramebufferCache(VulkanDevice &device, size_t capacity = 1024) : device(device), capacity(capacity)
        {
        }
        ~VulkanFramebufferCache()
        {
            Clear();
        }

        std::variant<FrameError, std::shared_ptr<VulkanCachedFramebuffer>>
        Acquire(VulkanFramebufferKey key, std::shared_ptr<VulkanCachedRenderPass> renderPass, std::span<const VkImageView> views);
        // Must run synchronously before ~VulkanImage() destroys any VkImageView or VkImage.
        void InvalidateImage(uint64_t imageId) noexcept;
        void Clear() noexcept
        {
            std::vector<std::shared_ptr<VulkanCachedFramebuffer>> removed;
            {
                std::lock_guard lock(mutex);
                removed.reserve(entries.size());
                for (auto &entry : entries)
                    removed.push_back(std::move(entry.value));
                index.clear();
                imageIndex.clear();
                entries.clear();
            }
            removed.clear();
        }
        void Reset() noexcept
        {
            std::vector<std::shared_ptr<VulkanCachedFramebuffer>> removed;
            {
                std::lock_guard lock(mutex);
                removed.reserve(entries.size());
                for (auto &entry : entries)
                    removed.push_back(std::move(entry.value));
                index.clear();
                imageIndex.clear();
                entries.clear();
                hits          = 0;
                misses        = 0;
                evictions     = 0;
                invalidations = 0;
            }
            removed.clear();
        }
        Stats GetStats() const noexcept
        {
            std::lock_guard lock(mutex);
            return {hits, misses, evictions, invalidations, entries.size()};
        }

    private:
        struct Entry {
            VulkanFramebufferKey                     key;
            std::shared_ptr<VulkanCachedFramebuffer> value;
        };
        struct KeyPtrHash {
            size_t operator()(const VulkanFramebufferKey *key) const noexcept
            {
                return VulkanFramebufferKeyHash{}(*key);
            }
        };
        struct KeyPtrEqual {
            bool operator()(const VulkanFramebufferKey *a, const VulkanFramebufferKey *b) const noexcept
            {
                return *a == *b;
            }
        };
        using EntryList = std::list<Entry>;

        void UnlinkFromImageIndex(EntryList::iterator it) noexcept;

        VulkanDevice                                                                                  &device;
        const size_t                                                                                   capacity;
        mutable std::mutex                                                                             mutex;
        EntryList                                                                                      entries;
        std::unordered_map<const VulkanFramebufferKey *, EntryList::iterator, KeyPtrHash, KeyPtrEqual> index;
        std::unordered_map<uint64_t, std::vector<EntryList::iterator>>                                 imageIndex;
        uint64_t                                                                                       hits          = 0;
        uint64_t                                                                                       misses        = 0;
        uint64_t                                                                                       evictions     = 0;
        uint64_t                                                                                       invalidations = 0;
    };
} // namespace sky::aurora
