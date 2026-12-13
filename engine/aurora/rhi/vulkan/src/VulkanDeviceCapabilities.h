//
// Created on 2026/10/28.
//

#pragma once

#include <VulkanFunctions.h>
#include <aurora/rhi/VulkanConfig.h>
#include <cstring>
#include <span>
#include <vector>

namespace sky::aurora {
    inline bool HasVulkanDeviceExtension(std::span<const VkExtensionProperties> extensions, const char *name)
    {
        for (const auto &extension : extensions)
            if (std::strcmp(extension.extensionName, name) == 0)
                return true;
        return false;
    }

    inline bool NegotiateVulkanSwapchainMaintenance(PFN_vkGetPhysicalDeviceFeatures2                  query,
                                                    VkPhysicalDevice                                  gpu,
                                                    bool                                              surfaceMaintenance,
                                                    std::span<const VkExtensionProperties>            extensions,
                                                    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT &feature,
                                                    std::vector<const char *>                        &enabled)
    {
        feature = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
        if (!query || !surfaceMaintenance || !HasVulkanDeviceExtension(extensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
            return false;
        VkPhysicalDeviceFeatures2 queried{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        queried.pNext = &feature;
        query(gpu, &queried);
        if (feature.swapchainMaintenance1 != VK_TRUE)
            return false;
        enabled.push_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
        return true;
    }

    struct VulkanDeviceNegotiation {
        VkPhysicalDeviceFeatures2                    core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        VkPhysicalDeviceFeatures                     enabledCore{};
        VkPhysicalDeviceShaderDrawParametersFeatures draw{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};
        VkPhysicalDeviceTimelineSemaphoreFeatures    timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        VkPhysicalDeviceSynchronization2Features     synchronization{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
        VkPhysicalDeviceDynamicRenderingFeatures     rendering{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
        VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR localRead{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR};
#endif
        std::vector<const char *>                    extensions;
        bool                                         renderPass2               = false;
        bool                                         dynamicRendering          = false;
        bool                                         dynamicRenderingSupported = false;
        bool                                         dynamicRenderingLocalRead = false;
        bool                                         storeOpNone               = false;

        VulkanDeviceNegotiation()                                           = default;
        VulkanDeviceNegotiation(const VulkanDeviceNegotiation &)            = delete;
        VulkanDeviceNegotiation &operator=(const VulkanDeviceNegotiation &) = delete;
    };

    inline const char *NegotiateVulkanDevice(PFN_vkGetPhysicalDeviceFeatures2       query,
                                             VkPhysicalDevice                       gpu,
                                             uint32_t                               apiVersion,
                                             std::span<const VkExtensionProperties> extensions,
                                             VulkanDeviceNegotiation               &result,
                                             const VulkanConfig                    &config = {})
    {
        if (apiVersion < VK_API_VERSION_1_1 || !query)
            return "AuroraVulkan requires Vulkan 1.1 feature queries";
        const bool core12 = apiVersion >= VK_API_VERSION_1_2;
        const bool core13 = apiVersion >= VK_API_VERSION_1_3;
#ifdef VK_API_VERSION_1_4
        const bool core14 = apiVersion >= VK_API_VERSION_1_4;
#else
        const bool core14 = false;
#endif
        const auto has    = [&](const char *name) { return HasVulkanDeviceExtension(extensions, name); };
        if (!core12 && !has(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME))
            return "AuroraVulkan requires timeline semaphores (core 1.2 or VK_KHR_timeline_semaphore)";
        if (!core13 && !has(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))
            return "AuroraVulkan requires synchronization2 (core 1.3 or VK_KHR_synchronization2)";
        result.renderPass2        = core12 || has(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
        const bool depthResolve   = core12 || (result.renderPass2 && has(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME));
        const bool queryRendering = core13 || (depthResolve && has(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME));
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
        const bool queryLocalRead = queryRendering && (core14 || has(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME));
#else
        const bool queryLocalRead = false;
#endif
        if (!result.renderPass2 && !queryRendering)
            return "AuroraVulkan requires render-pass2 or dynamic rendering";

        result.core.pNext            = &result.draw;
        result.draw.pNext            = &result.timeline;
        result.timeline.pNext        = &result.synchronization;
        result.synchronization.pNext = queryRendering ? &result.rendering : nullptr;
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
        result.rendering.pNext = queryLocalRead ? &result.localRead : nullptr;
#endif
        query(gpu, &result.core);
        result.enabledCore.samplerAnisotropy         = result.core.features.samplerAnisotropy;
        result.enabledCore.independentBlend          = result.core.features.independentBlend;
        result.enabledCore.multiDrawIndirect         = result.core.features.multiDrawIndirect;
        result.enabledCore.drawIndirectFirstInstance = result.core.features.drawIndirectFirstInstance;
        if (!result.timeline.timelineSemaphore)
            return "Selected GPU does not support timelineSemaphore";
        if (!result.synchronization.synchronization2)
            return "Selected GPU does not support synchronization2";
        result.dynamicRenderingSupported  = queryRendering && result.rendering.dynamicRendering == VK_TRUE;
        result.dynamicRendering           = config.dynamicRendering && result.dynamicRenderingSupported;
        result.rendering.dynamicRendering = result.dynamicRendering ? VK_TRUE : VK_FALSE;
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
        result.dynamicRenderingLocalRead =
            result.dynamicRendering && queryLocalRead && result.localRead.dynamicRenderingLocalRead == VK_TRUE;
        result.localRead.dynamicRenderingLocalRead = result.dynamicRenderingLocalRead ? VK_TRUE : VK_FALSE;
#endif
        if (!result.renderPass2 && !result.dynamicRendering)
            return "Selected GPU cannot provide the requested rendering configuration";

        if (!core12) {
            result.extensions.push_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
            if (result.renderPass2)
                result.extensions.push_back(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
            if (depthResolve)
                result.extensions.push_back(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME);
        }
        if (!core13) {
            result.extensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
            if (result.dynamicRendering)
                result.extensions.push_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
        }
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
        if (result.dynamicRenderingLocalRead && !core14)
            result.extensions.push_back(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
#endif
        // VK_ATTACHMENT_STORE_OP_NONE is core in Vulkan 1.3 and provided by dynamic_rendering or load_store_op_none.
        result.storeOpNone = core13 || result.dynamicRendering;
        if (!result.storeOpNone) {
#ifdef VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME
            if (has(VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME)) {
                result.extensions.push_back(VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME);
                result.storeOpNone = true;
            } else
#endif
                if (has(VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME)) {
                result.extensions.push_back(VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME);
                result.storeOpNone = true;
            }
        }
        // Unsupported optional feature structures must not enter the device enable chain.
        result.synchronization.pNext = result.dynamicRendering ? &result.rendering : nullptr;
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
        result.rendering.pNext = result.dynamicRenderingLocalRead ? &result.localRead : nullptr;
        result.localRead.pNext = nullptr;
#else
        result.rendering.pNext = nullptr;
#endif
        return nullptr;
    }

    inline void LoadVulkanPromotedFunctions(PFN_vkGetDeviceProcAddr query,
                                            VkDevice                device,
                                            uint32_t                apiVersion,
                                            bool                    dynamicRendering,
                                            bool                    renderPass2,
                                            VulkanDeviceFunctions  &fn,
                                            bool                    dynamicRenderingLocalRead = false)
    {
#define LOAD_PROMOTED(name, version) fn.name = reinterpret_cast<PFN_##name>(query(device, apiVersion >= version ? #name : #name "KHR"))
        LOAD_PROMOTED(vkGetSemaphoreCounterValue, VK_API_VERSION_1_2);
        LOAD_PROMOTED(vkWaitSemaphores, VK_API_VERSION_1_2);
        LOAD_PROMOTED(vkSignalSemaphore, VK_API_VERSION_1_2);
        LOAD_PROMOTED(vkQueueSubmit2, VK_API_VERSION_1_3);
        LOAD_PROMOTED(vkCmdPipelineBarrier2, VK_API_VERSION_1_3);
        if (dynamicRendering) {
            LOAD_PROMOTED(vkCmdBeginRendering, VK_API_VERSION_1_3);
            LOAD_PROMOTED(vkCmdEndRendering, VK_API_VERSION_1_3);
        } else {
            fn.vkCmdBeginRendering = nullptr;
            fn.vkCmdEndRendering   = nullptr;
        }
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
        if (dynamicRendering && dynamicRenderingLocalRead) {
#ifdef VK_API_VERSION_1_4
            const bool core14 = apiVersion >= VK_API_VERSION_1_4;
#else
            const bool core14 = false;
#endif
            fn.vkCmdSetRenderingAttachmentLocations = reinterpret_cast<PFN_vkCmdSetRenderingAttachmentLocationsKHR>(
                query(device, core14 ? "vkCmdSetRenderingAttachmentLocations" : "vkCmdSetRenderingAttachmentLocationsKHR"));
            fn.vkCmdSetRenderingInputAttachmentIndices = reinterpret_cast<PFN_vkCmdSetRenderingInputAttachmentIndicesKHR>(
                query(device, core14 ? "vkCmdSetRenderingInputAttachmentIndices" : "vkCmdSetRenderingInputAttachmentIndicesKHR"));
        } else {
            fn.vkCmdSetRenderingAttachmentLocations    = nullptr;
            fn.vkCmdSetRenderingInputAttachmentIndices = nullptr;
        }
#else
        (void)dynamicRenderingLocalRead;
#endif
        if (renderPass2) {
            LOAD_PROMOTED(vkCreateRenderPass2, VK_API_VERSION_1_2);
            LOAD_PROMOTED(vkCmdBeginRenderPass2, VK_API_VERSION_1_2);
            LOAD_PROMOTED(vkCmdNextSubpass2, VK_API_VERSION_1_2);
            LOAD_PROMOTED(vkCmdEndRenderPass2, VK_API_VERSION_1_2);
        } else {
            fn.vkCreateRenderPass2   = nullptr;
            fn.vkCmdBeginRenderPass2 = nullptr;
            fn.vkCmdNextSubpass2     = nullptr;
            fn.vkCmdEndRenderPass2   = nullptr;
        }
#undef LOAD_PROMOTED
    }

    inline bool HasVulkanRequiredFunctions(const VulkanDeviceFunctions &fn, bool dynamicRendering, bool renderPass2)
    {
        return fn.vkGetSemaphoreCounterValue && fn.vkWaitSemaphores && fn.vkSignalSemaphore && fn.vkQueueSubmit2 && fn.vkCmdPipelineBarrier2 &&
               (!dynamicRendering || (fn.vkCmdBeginRendering && fn.vkCmdEndRendering)) &&
               (!renderPass2 || (fn.vkCreateRenderPass2 && fn.vkCmdBeginRenderPass2 && fn.vkCmdNextSubpass2 && fn.vkCmdEndRenderPass2));
    }

} // namespace sky::aurora
