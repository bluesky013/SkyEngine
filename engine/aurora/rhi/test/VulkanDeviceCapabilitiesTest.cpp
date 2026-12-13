//
// Created on 2026/10/28.
//

#include <core/platform/Platform.h>

#if !SKY_PLATFORM_IOS
    #include "VulkanDeviceCapabilities.h"
    #include <algorithm>
    #include <gtest/gtest.h>
    #include <set>
    #include <string>

using namespace sky::aurora;

namespace {
    struct FeatureProbe {
        bool                         timeline        = true;
        bool                         synchronization = true;
        bool                         rendering       = true;
        bool                         localRead       = true;
        bool                         maintenance     = true;
        bool                         multiDrawIndirect     = true;
        bool                         firstInstanceIndirect = true;
        uint32_t                     calls           = 0;
        std::vector<VkStructureType> structures;
    };
    struct FunctionProbe {
        std::vector<std::string> requested;
        std::set<std::string>    missing;
    };
    thread_local FeatureProbe  *features  = nullptr;
    thread_local FunctionProbe *functions = nullptr;

    void VKAPI_CALL QueryFeatures(VkPhysicalDevice, VkPhysicalDeviceFeatures2 *value)
    {
        ++features->calls;
        value->features.samplerAnisotropy = VK_TRUE;
        value->features.multiDrawIndirect         = features->multiDrawIndirect;
        value->features.drawIndirectFirstInstance = features->firstInstanceIndirect;
        value->features.geometryShader            = VK_TRUE;
        for (auto *entry = static_cast<VkBaseOutStructure *>(value->pNext); entry; entry = entry->pNext) {
            features->structures.push_back(entry->sType);
            switch (entry->sType) {
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES:
                static_cast<VkPhysicalDeviceShaderDrawParametersFeatures *>(static_cast<void *>(entry))->shaderDrawParameters = VK_TRUE;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES:
                static_cast<VkPhysicalDeviceTimelineSemaphoreFeatures *>(static_cast<void *>(entry))->timelineSemaphore = features->timeline;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES:
                static_cast<VkPhysicalDeviceSynchronization2Features *>(static_cast<void *>(entry))->synchronization2 = features->synchronization;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES:
                static_cast<VkPhysicalDeviceDynamicRenderingFeatures *>(static_cast<void *>(entry))->dynamicRendering = features->rendering;
                break;
#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR:
                static_cast<VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR *>(static_cast<void *>(entry))->dynamicRenderingLocalRead =
                    features->localRead;
                break;
#endif
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT:
                static_cast<VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT *>(static_cast<void *>(entry))->swapchainMaintenance1 =
                    features->maintenance;
                break;
            default: ADD_FAILURE() << "Unexpected feature structure " << entry->sType; break;
            }
        }
    }
    void VKAPI_CALL NativeEntry()
    {
    }
    PFN_vkVoidFunction VKAPI_CALL QueryFunction(VkDevice, const char *name)
    {
        functions->requested.emplace_back(name);
        return functions->missing.contains(name) ? nullptr : NativeEntry;
    }
    std::vector<VkExtensionProperties> Extensions(std::initializer_list<const char *> names)
    {
        std::vector<VkExtensionProperties> result;
        for (const auto *name : names) {
            VkExtensionProperties value{};
            std::strncpy(value.extensionName, name, sizeof(value.extensionName) - 1);
            result.push_back(value);
        }
        return result;
    }
    std::set<std::string> EnabledExtensions(const VulkanDeviceNegotiation &value)
    {
        return {value.extensions.begin(), value.extensions.end()};
    }
    class VulkanDeviceCapabilityTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            features  = &featureProbe;
            functions = &functionProbe;
        }
        void TearDown() override
        {
            features  = nullptr;
            functions = nullptr;
        }
        FeatureProbe  featureProbe;
        FunctionProbe functionProbe;
    };
} // namespace

TEST_F(VulkanDeviceCapabilityTest, MissingOptionalMaintenanceDoesNotQueryOrEnableIt)
{
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT feature{};
    std::vector<const char *>                        enabled{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    const auto                                       advertised = Extensions({VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME});
    EXPECT_FALSE(NegotiateVulkanSwapchainMaintenance(QueryFeatures, VK_NULL_HANDLE, true, {}, feature, enabled));
    EXPECT_FALSE(NegotiateVulkanSwapchainMaintenance(QueryFeatures, VK_NULL_HANDLE, false, advertised, feature, enabled));
    EXPECT_FALSE(NegotiateVulkanSwapchainMaintenance(nullptr, VK_NULL_HANDLE, true, advertised, feature, enabled));
    EXPECT_EQ(featureProbe.calls, 0U);
    EXPECT_EQ(enabled.size(), 1U);
    EXPECT_EQ(feature.swapchainMaintenance1, VK_FALSE);
}

TEST_F(VulkanDeviceCapabilityTest, MaintenanceRequiresBothExtensionAndFeature)
{
    const auto                                       advertised = Extensions({VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME});
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT feature{};
    std::vector<const char *>                        enabled;
    featureProbe.maintenance = false;
    EXPECT_FALSE(NegotiateVulkanSwapchainMaintenance(QueryFeatures, VK_NULL_HANDLE, true, advertised, feature, enabled));
    EXPECT_TRUE(enabled.empty());
    featureProbe.maintenance = true;
    EXPECT_TRUE(NegotiateVulkanSwapchainMaintenance(QueryFeatures, VK_NULL_HANDLE, true, advertised, feature, enabled));
    ASSERT_EQ(enabled.size(), 1U);
    EXPECT_STREQ(enabled.front(), VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    EXPECT_EQ(featureProbe.calls, 2U);
    EXPECT_EQ(feature.swapchainMaintenance1, VK_TRUE);
}

TEST_F(VulkanDeviceCapabilityTest, Vulkan11QueriesAdvertisedKHRFeaturesAndUsesTheRenderPassCompiler)
{
    const auto              extensions = Extensions({VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
                                                     VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME});
    VulkanDeviceNegotiation negotiated;
    ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_1, extensions, negotiated), nullptr);
    EXPECT_FALSE(negotiated.dynamicRendering);
    EXPECT_TRUE(negotiated.renderPass2);
    EXPECT_EQ(negotiated.draw.shaderDrawParameters, VK_TRUE);
    EXPECT_EQ(negotiated.core.features.samplerAnisotropy, VK_TRUE);
    EXPECT_EQ(featureProbe.structures, (std::vector<VkStructureType>{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
                                                                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
                                                                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES}));
    EXPECT_EQ(EnabledExtensions(negotiated),
              (std::set<std::string>{VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
                                     VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME}));
    EXPECT_EQ(negotiated.synchronization.pNext, nullptr);
}

TEST_F(VulkanDeviceCapabilityTest, Core13DoesNotRequirePromotedExtensionNames)
{
    VulkanDeviceNegotiation negotiated;
    ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_3, {}, negotiated), nullptr);
    EXPECT_TRUE(negotiated.dynamicRendering);
    EXPECT_TRUE(negotiated.renderPass2);
    EXPECT_TRUE(negotiated.extensions.empty());
    EXPECT_EQ(featureProbe.structures.size(), 4U);
    EXPECT_EQ(featureProbe.structures.back(), VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES);
}

TEST_F(VulkanDeviceCapabilityTest, EnablesOnlySupportedIndirectCoreFeatures)
{
    for (const bool multiDraw : {false, true}) {
        for (const bool firstInstance : {false, true}) {
            featureProbe.multiDrawIndirect     = multiDraw;
            featureProbe.firstInstanceIndirect = firstInstance;
            VulkanDeviceNegotiation negotiated;
            ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_3, {}, negotiated), nullptr);
            EXPECT_EQ(negotiated.enabledCore.multiDrawIndirect, multiDraw ? VK_TRUE : VK_FALSE);
            EXPECT_EQ(negotiated.enabledCore.drawIndirectFirstInstance, firstInstance ? VK_TRUE : VK_FALSE);
            EXPECT_EQ(negotiated.enabledCore.samplerAnisotropy, VK_TRUE);
            EXPECT_EQ(negotiated.enabledCore.geometryShader, VK_FALSE);
        }
    }
}

TEST_F(VulkanDeviceCapabilityTest, Core12UsesItsCoreTimelineAndRenderPassWithKHRSyncAndRendering)
{
    const auto              extensions = Extensions({VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME});
    VulkanDeviceNegotiation negotiated;
    ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_2, extensions, negotiated), nullptr);
    EXPECT_TRUE(negotiated.dynamicRendering);
    EXPECT_EQ(EnabledExtensions(negotiated),
              (std::set<std::string>{VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME}));
}

TEST_F(VulkanDeviceCapabilityTest, Vulkan11DynamicRenderingEnablesItsAdvertisedDependencies)
{
    const auto extensions =
        Extensions({VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
                    VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME});
    VulkanDeviceNegotiation negotiated;
    ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_1, extensions, negotiated), nullptr);
    EXPECT_TRUE(negotiated.dynamicRendering);
    EXPECT_EQ(EnabledExtensions(negotiated).size(), extensions.size());
    EXPECT_EQ(negotiated.synchronization.pNext, &negotiated.rendering);
}

TEST_F(VulkanDeviceCapabilityTest, MissingDynamicDependencyKeepsOnlyTheAvailableRenderPassPath)
{
    const auto              extensions = Extensions({VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
                                                     VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME});
    VulkanDeviceNegotiation negotiated;
    ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_1, extensions, negotiated), nullptr);
    EXPECT_FALSE(negotiated.dynamicRendering);
    EXPECT_EQ(featureProbe.structures.size(), 3U);
    EXPECT_FALSE(EnabledExtensions(negotiated).contains(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME));
}

TEST_F(VulkanDeviceCapabilityTest, AdvertisedButFalseDynamicFeatureIsNotEnabled)
{
    featureProbe.rendering             = false;
    const auto              extensions = Extensions({VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME});
    VulkanDeviceNegotiation negotiated;
    ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_2, extensions, negotiated), nullptr);
    EXPECT_FALSE(negotiated.dynamicRendering);
    EXPECT_EQ(featureProbe.structures.size(), 4U);
    EXPECT_EQ(negotiated.synchronization.pNext, nullptr);
    EXPECT_EQ(EnabledExtensions(negotiated), (std::set<std::string>{VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME}));
}

TEST_F(VulkanDeviceCapabilityTest, MissingRequiredExtensionFailsBeforeAnyFeatureQuery)
{
    for (const auto *missing :
         {VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME}) {
        auto extensions = Extensions(
            {VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME});
        std::erase_if(extensions, [&](const auto &extension) { return std::strcmp(extension.extensionName, missing) == 0; });
        VulkanDeviceNegotiation negotiated;
        EXPECT_NE(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_1, extensions, negotiated), nullptr);
    }
    EXPECT_EQ(featureProbe.calls, 0U);
}

TEST_F(VulkanDeviceCapabilityTest, RequiredFeaturesCannotBeInventedFromExtensionNames)
{
    const auto extensions =
        Extensions({VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME});
    for (const bool missingTimeline : {false, true}) {
        featureProbe.timeline        = !missingTimeline;
        featureProbe.synchronization = missingTimeline;
        VulkanDeviceNegotiation negotiated;
        EXPECT_NE(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_1, extensions, negotiated), nullptr);
        EXPECT_TRUE(negotiated.extensions.empty());
    }
}

TEST_F(VulkanDeviceCapabilityTest, Vulkan10OrMissingFeatureQueryIsRejected)
{
    VulkanDeviceNegotiation oldDevice, missingQuery;
    EXPECT_NE(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_0, {}, oldDevice), nullptr);
    EXPECT_NE(NegotiateVulkanDevice(nullptr, VK_NULL_HANDLE, VK_API_VERSION_1_3, {}, missingQuery), nullptr);
    EXPECT_EQ(featureProbe.calls, 0U);
}

TEST_F(VulkanDeviceCapabilityTest, Vulkan11UsesKHRCommandsEvenWhenCoreTrampolinesExist)
{
    VulkanDeviceFunctions fn;
    fn.vkCmdBeginRendering = reinterpret_cast<PFN_vkCmdBeginRendering>(NativeEntry);
    LoadVulkanPromotedFunctions(QueryFunction, VK_NULL_HANDLE, VK_API_VERSION_1_1, false, true, fn);
    ASSERT_EQ(functionProbe.requested.size(), 9U);
    EXPECT_TRUE(HasVulkanRequiredFunctions(fn, false, true));
    EXPECT_EQ(fn.vkCmdBeginRendering, nullptr);
    EXPECT_EQ(fn.vkCmdEndRendering, nullptr);
    for (const auto &name : functionProbe.requested)
        EXPECT_TRUE(name.ends_with("KHR")) << name;
    EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkQueueSubmit2KHR"), 1);
    EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkGetSemaphoreCounterValueKHR"), 1);
    EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkCreateRenderPass2KHR"), 1);
}

TEST_F(VulkanDeviceCapabilityTest, Vulkan13UsesCoreCommandsWithoutRequiringKHRExports)
{
    VulkanDeviceFunctions fn;
    LoadVulkanPromotedFunctions(QueryFunction, VK_NULL_HANDLE, VK_API_VERSION_1_3, true, true, fn);
    ASSERT_EQ(functionProbe.requested.size(), 11U);
    EXPECT_TRUE(HasVulkanRequiredFunctions(fn, true, true));
    for (const auto &name : functionProbe.requested)
        EXPECT_FALSE(name.ends_with("KHR")) << name;
}

TEST_F(VulkanDeviceCapabilityTest, Vulkan12LoadsTheCorrectMixedCommandFamilies)
{
    VulkanDeviceFunctions fn;
    LoadVulkanPromotedFunctions(QueryFunction, VK_NULL_HANDLE, VK_API_VERSION_1_2, true, true, fn);
    EXPECT_TRUE(HasVulkanRequiredFunctions(fn, true, true));
    EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkGetSemaphoreCounterValue"), 1);
    EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkCreateRenderPass2"), 1);
    EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkQueueSubmit2KHR"), 1);
    EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkCmdBeginRenderingKHR"), 1);
}

TEST_F(VulkanDeviceCapabilityTest, AnEnabledFeatureWithAMissingRequiredCommandIsRejected)
{
    for (const auto *missing : {"vkQueueSubmit2KHR", "vkCmdPipelineBarrier2KHR", "vkGetSemaphoreCounterValueKHR", "vkWaitSemaphoresKHR",
                                "vkSignalSemaphoreKHR", "vkCreateRenderPass2KHR", "vkCmdBeginRenderPass2KHR", "vkCmdNextSubpass2KHR",
                                "vkCmdEndRenderPass2KHR", "vkCmdBeginRenderingKHR", "vkCmdEndRenderingKHR"}) {
        functionProbe.missing = {missing};
        VulkanDeviceFunctions fn;
        LoadVulkanPromotedFunctions(QueryFunction, VK_NULL_HANDLE, VK_API_VERSION_1_1, true, true, fn);
        EXPECT_FALSE(HasVulkanRequiredFunctions(fn, true, true)) << missing;
    }
}

TEST_F(VulkanDeviceCapabilityTest, DisabledDynamicPreferenceKeepsSupportButDoesNotEnableItsFeatureOrExtension)
{
    const auto              extensions = Extensions({VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME});
    VulkanDeviceNegotiation negotiated;
    ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_2, extensions, negotiated, {false}), nullptr);
    EXPECT_TRUE(negotiated.dynamicRenderingSupported);
    EXPECT_FALSE(negotiated.dynamicRendering);
    EXPECT_EQ(negotiated.rendering.dynamicRendering, VK_FALSE);
    EXPECT_EQ(negotiated.synchronization.pNext, nullptr);
    EXPECT_FALSE(EnabledExtensions(negotiated).contains(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME));
    EXPECT_TRUE(negotiated.renderPass2);
    EXPECT_FALSE(negotiated.storeOpNone);
}

TEST_F(VulkanDeviceCapabilityTest, StoreOpNoneUsesCore13DynamicRenderingOrExtension)
{
    {
        VulkanDeviceNegotiation negotiated;
        ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_3, {}, negotiated), nullptr);
        EXPECT_TRUE(negotiated.storeOpNone);
        EXPECT_TRUE(negotiated.extensions.empty());
    }
    {
        const auto              extensions = Extensions({VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME});
        VulkanDeviceNegotiation negotiated;
        ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_2, extensions, negotiated), nullptr);
        EXPECT_TRUE(negotiated.dynamicRendering);
        EXPECT_TRUE(negotiated.storeOpNone);
        EXPECT_EQ(EnabledExtensions(negotiated),
                  (std::set<std::string>{VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME}));
    }
    {
        const auto              extensions = Extensions({VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME});
        VulkanDeviceNegotiation negotiated;
        ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_2, extensions, negotiated), nullptr);
        EXPECT_FALSE(negotiated.dynamicRendering);
        EXPECT_TRUE(negotiated.storeOpNone);
        EXPECT_EQ(EnabledExtensions(negotiated),
                  (std::set<std::string>{VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME}));
    }
}

#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME
TEST_F(VulkanDeviceCapabilityTest, DynamicRenderingLocalReadNegotiatesExtensionAndLoadsCommands)
{
    {
        const auto              extensions = Extensions({VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME});
        VulkanDeviceNegotiation negotiated;
        ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_3, extensions, negotiated), nullptr);
        EXPECT_TRUE(negotiated.dynamicRendering);
        EXPECT_TRUE(negotiated.dynamicRenderingLocalRead);
        EXPECT_EQ(negotiated.rendering.pNext, &negotiated.localRead);
        EXPECT_EQ(EnabledExtensions(negotiated), (std::set<std::string>{VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME}));

        VulkanDeviceFunctions fn;
        LoadVulkanPromotedFunctions(QueryFunction, VK_NULL_HANDLE, VK_API_VERSION_1_3, true, true, fn, true);
        EXPECT_NE(fn.vkCmdSetRenderingAttachmentLocations, nullptr);
        EXPECT_NE(fn.vkCmdSetRenderingInputAttachmentIndices, nullptr);
        EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkCmdSetRenderingAttachmentLocationsKHR"), 1);
        EXPECT_EQ(std::count(functionProbe.requested.begin(), functionProbe.requested.end(), "vkCmdSetRenderingInputAttachmentIndicesKHR"), 1);
    }
    {
        featureProbe.localRead             = false;
        const auto              extensions = Extensions({VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME});
        VulkanDeviceNegotiation negotiated;
        ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_3, extensions, negotiated), nullptr);
        EXPECT_TRUE(negotiated.dynamicRendering);
        EXPECT_FALSE(negotiated.dynamicRenderingLocalRead);
        EXPECT_EQ(negotiated.rendering.pNext, nullptr);
        EXPECT_TRUE(negotiated.extensions.empty());
    }
    {
        featureProbe.localRead             = true;
        const auto              extensions = Extensions({VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME});
        VulkanDeviceNegotiation negotiated;
        ASSERT_EQ(NegotiateVulkanDevice(QueryFeatures, VK_NULL_HANDLE, VK_API_VERSION_1_3, extensions, negotiated, {false}), nullptr);
        EXPECT_FALSE(negotiated.dynamicRendering);
        EXPECT_FALSE(negotiated.dynamicRenderingLocalRead);
        EXPECT_EQ(negotiated.synchronization.pNext, nullptr);
        EXPECT_TRUE(negotiated.extensions.empty());
    }
}
#endif
#endif
