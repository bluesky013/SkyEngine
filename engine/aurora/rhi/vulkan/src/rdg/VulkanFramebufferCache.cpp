#include "VulkanFramebufferCache.h"

#include "VulkanGraphResources.h"
#include <VulkanDevice.h>
#include <algorithm>

namespace sky::aurora {
    VulkanCachedFramebuffer::~VulkanCachedFramebuffer()
    {
        if (handle != VK_NULL_HANDLE)
            device.GetDeviceFn().vkDestroyFramebuffer(device.GetNativeHandle(), handle, nullptr);
    }

    void VulkanFramebufferKey::FinalizeHash() noexcept
    {
        uint64_t h = 0xcbf29ce484222325ull;
        h          = detail::MixHash64(h, epoch);
        h          = detail::MixHash64(h, renderPassIdentity);
        h          = detail::MixHash64(h, static_cast<uint64_t>(std::hash<VkRenderPass>{}(renderPassHandle)));
        h          = detail::MixHash64(h, (uint64_t(width) << 32) | height);
        h          = detail::MixHash64(h, (uint64_t(layers) << 32) | attachmentCount);
        const uint32_t clamped = std::min<uint32_t>(attachmentCount, MAX_VULKAN_RENDER_PASS_ATTACHMENTS);
        for (uint32_t i = 0; i < clamped; ++i) {
            const auto &att = attachments[i];
            h               = detail::MixHash64(h, att.imageId);
            h               = detail::MixHash64(h, (uint64_t(att.view.viewType) << 32) | att.view.aspectMask);
            h               = detail::MixHash64(h, (uint64_t(att.view.baseMip) << 32) | att.view.mipCount);
            h               = detail::MixHash64(h, (uint64_t(att.view.baseLayer) << 32) | att.view.layerCount);
        }
        hash = h;
    }

    bool VulkanFramebufferKey::operator==(const VulkanFramebufferKey &other) const noexcept
    {
        if (hash != other.hash || epoch != other.epoch || renderPassIdentity != other.renderPassIdentity ||
            renderPassHandle != other.renderPassHandle || width != other.width || height != other.height || layers != other.layers ||
            attachmentCount != other.attachmentCount)
            return false;
        const uint32_t clamped = std::min<uint32_t>(attachmentCount, MAX_VULKAN_RENDER_PASS_ATTACHMENTS);
        for (uint32_t i = 0; i < clamped; ++i)
            if (attachments[i] != other.attachments[i])
                return false;
        return true;
    }

    void VulkanFramebufferCache::UnlinkFromImageIndex(EntryList::iterator it) noexcept
    {
        const uint32_t clamped = std::min<uint32_t>(it->key.attachmentCount, MAX_VULKAN_RENDER_PASS_ATTACHMENTS);
        for (uint32_t i = 0; i < clamped; ++i) {
            const uint64_t imageId = it->key.attachments[i].imageId;
            if (!imageId)
                continue;
            if (const auto found = imageIndex.find(imageId); found != imageIndex.end()) {
                auto &vec = found->second;
                std::erase(vec, it);
                if (vec.empty())
                    imageIndex.erase(found);
            }
        }
    }

    std::variant<FrameError, std::shared_ptr<VulkanCachedFramebuffer>>
    VulkanFramebufferCache::Acquire(VulkanFramebufferKey                    key,
                                    std::shared_ptr<VulkanCachedRenderPass> renderPass,
                                    std::span<const VkImageView>            views)
    {
        if (!renderPass || !renderPass->handle || key.attachmentCount != views.size() || key.attachmentCount > MAX_VULKAN_RENDER_PASS_ATTACHMENTS)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid Vulkan framebuffer cache parameters"};
        key.renderPassIdentity = renderPass->identity;
        key.renderPassHandle   = renderPass->handle;
        key.FinalizeHash();

        {
            std::lock_guard lock(mutex);
            if (const auto found = index.find(&key); found != index.end()) {
                entries.splice(entries.begin(), entries, found->second);
                ++hits;
                return entries.front().value;
            }
        }

        VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        info.renderPass      = renderPass->handle;
        info.attachmentCount = key.attachmentCount;
        info.pAttachments    = views.data();
        info.width           = key.width;
        info.height          = key.height;
        info.layers          = key.layers;
        VkFramebuffer fb     = VK_NULL_HANDLE;
        const auto    status = device.GetDeviceFn().vkCreateFramebuffer(device.GetNativeHandle(), &info, nullptr, &fb);
        if (status != VK_SUCCESS)
            return VulkanFrameError(status, FrameErrorCode::COMPILE_FAILED);

        auto                                     created = std::make_shared<VulkanCachedFramebuffer>(device, std::move(renderPass), fb);
        std::shared_ptr<VulkanCachedFramebuffer> evicted;
        {
            std::lock_guard lock(mutex);
            if (const auto found = index.find(&key); found != index.end()) {
                entries.splice(entries.begin(), entries, found->second);
                ++hits;
                return entries.front().value;
            }
            ++misses;
            if (capacity) {
                entries.push_front({std::move(key), created});
                const auto it = entries.begin();
                index.emplace(&it->key, it);
                const uint32_t clamped = std::min<uint32_t>(it->key.attachmentCount, MAX_VULKAN_RENDER_PASS_ATTACHMENTS);
                for (uint32_t i = 0; i < clamped; ++i) {
                    const uint64_t imageId = it->key.attachments[i].imageId;
                    if (!imageId)
                        continue;
                    bool duplicate = false;
                    for (uint32_t j = 0; j < i; ++j)
                        if (it->key.attachments[j].imageId == imageId) {
                            duplicate = true;
                            break;
                        }
                    if (!duplicate)
                        imageIndex[imageId].push_back(it);
                }
                if (entries.size() > capacity) {
                    const auto back = std::prev(entries.end());
                    index.erase(&back->key);
                    UnlinkFromImageIndex(back);
                    evicted = std::move(back->value);
                    entries.pop_back();
                    ++evictions;
                }
            }
        }
        return created;
    }

    void VulkanFramebufferCache::InvalidateImage(uint64_t imageId) noexcept
    {
        if (!imageId)
            return;
        std::vector<std::shared_ptr<VulkanCachedFramebuffer>> removed;
        {
            std::lock_guard lock(mutex);
            const auto      found = imageIndex.find(imageId);
            if (found == imageIndex.end())
                return;
            auto list = std::move(found->second);
            imageIndex.erase(found);
            removed.reserve(list.size());
            for (const auto it : list) {
                index.erase(&it->key);
                UnlinkFromImageIndex(it);
                removed.push_back(std::move(it->value));
                entries.erase(it);
                ++invalidations;
            }
        }
        // Destroy collected framebuffers outside the lock before returning to ~VulkanImage().
        removed.clear();
    }
} // namespace sky::aurora
