//
// Created on 2026/04/07.
//

#include <VulkanFunctions.h>

#include "VulkanDeviceCapabilities.h"
#include <mutex>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#elif defined(__APPLE__)
    #include <dlfcn.h>
#else
    #include <dlfcn.h>
#endif

namespace sky::aurora {

    static std::mutex g_vulkanLibraryMutex;
    static void      *g_vulkanLibrary         = nullptr;
    static uint32_t   g_vulkanLibraryRefCount = 0;

    bool LoadVulkanLibrary(VulkanGlobalFunctions &fn)
    {
        std::lock_guard lock(g_vulkanLibraryMutex);
        if (g_vulkanLibrary == nullptr) {
#if defined(_WIN32)
            g_vulkanLibrary = LoadLibraryA("vulkan-1.dll");
#elif defined(__APPLE__)
    #ifdef SKY_VULKAN_LIBRARY_PATH
            g_vulkanLibrary = dlopen(SKY_VULKAN_LIBRARY_PATH, RTLD_NOW | RTLD_LOCAL);
    #endif
            if (g_vulkanLibrary == nullptr) {
                g_vulkanLibrary = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
            }
            if (g_vulkanLibrary == nullptr) {
                g_vulkanLibrary = dlopen("libvulkan.dylib", RTLD_NOW | RTLD_LOCAL);
            }
            if (g_vulkanLibrary == nullptr) {
                g_vulkanLibrary = dlopen("libMoltenVK.dylib", RTLD_NOW | RTLD_LOCAL);
            }
#elif defined(__ANDROID__) || defined(__OHOS__)
            g_vulkanLibrary = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
#else
            g_vulkanLibrary = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
            if (g_vulkanLibrary == nullptr) {
                g_vulkanLibrary = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
            }
#endif
            if (g_vulkanLibrary == nullptr) {
                return false;
            }
        }

#if defined(_WIN32)
        fn.vkGetInstanceProcAddr =
            reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(static_cast<HMODULE>(g_vulkanLibrary), "vkGetInstanceProcAddr"));
#else
        fn.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(g_vulkanLibrary, "vkGetInstanceProcAddr"));
#endif
        if (fn.vkGetInstanceProcAddr == nullptr) {
            if (g_vulkanLibraryRefCount == 0) {
#if defined(_WIN32)
                FreeLibrary(static_cast<HMODULE>(g_vulkanLibrary));
#else
                dlclose(g_vulkanLibrary);
#endif
                g_vulkanLibrary = nullptr;
            }
            return false;
        }
        ++g_vulkanLibraryRefCount;

        // Load global-level functions via vkGetInstanceProcAddr(VK_NULL_HANDLE, ...)
        const auto gipa               = fn.vkGetInstanceProcAddr;
        fn.vkEnumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
        fn.vkEnumerateInstanceExtensionProperties =
            reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
        fn.vkEnumerateInstanceLayerProperties =
            reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(gipa(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties"));
        fn.vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));

        return true;
    }

    void UnloadVulkanLibrary()
    {
        std::lock_guard lock(g_vulkanLibraryMutex);
        if (g_vulkanLibrary == nullptr || g_vulkanLibraryRefCount == 0) {
            return;
        }
        if (--g_vulkanLibraryRefCount == 0) {
#if defined(_WIN32)
            FreeLibrary(static_cast<HMODULE>(g_vulkanLibrary));
#else
            dlclose(g_vulkanLibrary);
#endif
            g_vulkanLibrary = nullptr;
        }
    }

    void LoadInstanceFunctions(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VulkanInstanceFunctions &fn)
    {
#define LOAD_INSTANCE(name) fn.name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
        LOAD_INSTANCE(vkDestroyInstance);
        LOAD_INSTANCE(vkEnumeratePhysicalDevices);
        LOAD_INSTANCE(vkEnumerateDeviceExtensionProperties);
        LOAD_INSTANCE(vkGetPhysicalDeviceProperties);
        LOAD_INSTANCE(vkGetPhysicalDeviceProperties2);
        LOAD_INSTANCE(vkGetPhysicalDeviceMemoryProperties);
        LOAD_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties);
        LOAD_INSTANCE(vkGetPhysicalDeviceFeatures2);
        LOAD_INSTANCE(vkGetPhysicalDeviceFormatProperties);
        LOAD_INSTANCE(vkGetPhysicalDeviceImageFormatProperties);
        LOAD_INSTANCE(vkCreateDevice);
        LOAD_INSTANCE(vkGetDeviceProcAddr);

        // optional debug utils
        LOAD_INSTANCE(vkCreateDebugUtilsMessengerEXT);
        LOAD_INSTANCE(vkDestroyDebugUtilsMessengerEXT);
        LOAD_INSTANCE(vkSetDebugUtilsObjectNameEXT);

        // surface
        LOAD_INSTANCE(vkDestroySurfaceKHR);
        LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
        LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceFormatsKHR);
        LOAD_INSTANCE(vkGetPhysicalDeviceSurfacePresentModesKHR);
        LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceSupportKHR);

#if defined(VK_USE_PLATFORM_METAL_EXT)
        LOAD_INSTANCE(vkCreateMetalSurfaceEXT);
#endif
#if defined(VK_USE_PLATFORM_WIN32_KHR)
        LOAD_INSTANCE(vkCreateWin32SurfaceKHR);
#endif
#if defined(VK_USE_PLATFORM_ANDROID_KHR)
        LOAD_INSTANCE(vkCreateAndroidSurfaceKHR);
#endif
#if defined(VK_USE_PLATFORM_OHOS)
        LOAD_INSTANCE(vkCreateSurfaceOHOS);
#endif
#undef LOAD_INSTANCE
    }

    void LoadDeviceFunctions(PFN_vkGetDeviceProcAddr gdpa,
                             VkDevice                device,
                             VulkanDeviceFunctions  &fn,
                             uint32_t                apiVersion,
                             bool                    dynamicRendering,
                             bool                    renderPass2,
                             bool                    dynamicRenderingLocalRead)
    {
#define LOAD_DEVICE(name) fn.name = reinterpret_cast<PFN_##name>(gdpa(device, #name))
        LOAD_DEVICE(vkDestroyDevice);
        LOAD_DEVICE(vkDeviceWaitIdle);
        LOAD_DEVICE(vkGetDeviceQueue);
        LOAD_DEVICE(vkCreateQueryPool);
        LOAD_DEVICE(vkDestroyQueryPool);
        LOAD_DEVICE(vkCmdResetQueryPool);
        LOAD_DEVICE(vkCmdWriteTimestamp);
        LOAD_DEVICE(vkGetQueryPoolResults);

        LOAD_DEVICE(vkCreateFence);
        LOAD_DEVICE(vkDestroyFence);
        LOAD_DEVICE(vkWaitForFences);
        LOAD_DEVICE(vkResetFences);
        LOAD_DEVICE(vkGetFenceStatus);

        LOAD_DEVICE(vkCreateSemaphore);
        LOAD_DEVICE(vkDestroySemaphore);

        LOAD_DEVICE(vkCreateCommandPool);
        LOAD_DEVICE(vkDestroyCommandPool);
        LOAD_DEVICE(vkResetCommandPool);
        LOAD_DEVICE(vkAllocateCommandBuffers);
        LOAD_DEVICE(vkFreeCommandBuffers);
        LOAD_DEVICE(vkBeginCommandBuffer);
        LOAD_DEVICE(vkEndCommandBuffer);

        LOAD_DEVICE(vkCreateShaderModule);
        LOAD_DEVICE(vkDestroyShaderModule);

        LOAD_DEVICE(vkCreateSampler);
        LOAD_DEVICE(vkDestroySampler);

        LOAD_DEVICE(vkCreatePipelineLayout);
        LOAD_DEVICE(vkDestroyPipelineLayout);
        LOAD_DEVICE(vkCreateGraphicsPipelines);
        LOAD_DEVICE(vkCreateComputePipelines);
        LOAD_DEVICE(vkDestroyPipeline);

        LOAD_DEVICE(vkCreateDescriptorSetLayout);
        LOAD_DEVICE(vkDestroyDescriptorSetLayout);
        LOAD_DEVICE(vkCreateDescriptorPool);
        LOAD_DEVICE(vkDestroyDescriptorPool);
        LOAD_DEVICE(vkResetDescriptorPool);
        LOAD_DEVICE(vkAllocateDescriptorSets);
        LOAD_DEVICE(vkFreeDescriptorSets);
        LOAD_DEVICE(vkUpdateDescriptorSets);
        LOAD_DEVICE(vkCreateDescriptorUpdateTemplate);
        LOAD_DEVICE(vkDestroyDescriptorUpdateTemplate);
        LOAD_DEVICE(vkUpdateDescriptorSetWithTemplate);

        LOAD_DEVICE(vkCmdPushConstants);

        LOAD_DEVICE(vkCreateImage);
        LOAD_DEVICE(vkCreateImageView);
        LOAD_DEVICE(vkDestroyImageView);
        LOAD_DEVICE(vkDestroyImage);
        LOAD_DEVICE(vkGetImageMemoryRequirements);
        LOAD_DEVICE(vkCreateBuffer);
        LOAD_DEVICE(vkDestroyBuffer);
        LOAD_DEVICE(vkGetBufferMemoryRequirements);

        LOAD_DEVICE(vkQueueSubmit);
        LOAD_DEVICE(vkQueueWaitIdle);
        LOAD_DEVICE(vkQueuePresentKHR);

        // swapchain
        LOAD_DEVICE(vkCreateSwapchainKHR);
        LOAD_DEVICE(vkDestroySwapchainKHR);
        LOAD_DEVICE(vkGetSwapchainImagesKHR);
        LOAD_DEVICE(vkAcquireNextImageKHR);
        LOAD_DEVICE(vkReleaseSwapchainImagesEXT);

        LOAD_DEVICE(vkDestroyRenderPass);
        LOAD_DEVICE(vkCreateFramebuffer);
        LOAD_DEVICE(vkDestroyFramebuffer);

        // draw commands
        LOAD_DEVICE(vkCmdDraw);
        LOAD_DEVICE(vkCmdExecuteCommands);
        LOAD_DEVICE(vkCmdDrawIndexed);
        LOAD_DEVICE(vkCmdDrawIndirect);
        LOAD_DEVICE(vkCmdDrawIndexedIndirect);

        // compute
        LOAD_DEVICE(vkCmdDispatch);
        LOAD_DEVICE(vkCmdDispatchIndirect);

        // state
        LOAD_DEVICE(vkCmdBindPipeline);
        LOAD_DEVICE(vkCmdBindDescriptorSets);
        LOAD_DEVICE(vkCmdBindVertexBuffers);
        LOAD_DEVICE(vkCmdBindIndexBuffer);
        LOAD_DEVICE(vkCmdSetViewport);
        LOAD_DEVICE(vkCmdSetScissor);

        // transfer
        LOAD_DEVICE(vkCmdCopyBuffer);
        LOAD_DEVICE(vkCmdCopyBufferToImage);
        LOAD_DEVICE(vkCmdCopyImageToBuffer);
        LOAD_DEVICE(vkCmdBlitImage);
        LOAD_DEVICE(vkCmdResolveImage);

#undef LOAD_DEVICE
        LoadVulkanPromotedFunctions(gdpa, device, apiVersion, dynamicRendering, renderPass2, fn, dynamicRenderingLocalRead);
    }

} // namespace sky::aurora
