#include <animation/assets/SkeletonAssetReflection.h>
#include <aurora/adaptor/AuroraReflection.h>
#include <aurora/adaptor/assets/AuroraAssetReflection.h>
#include <aurora/shader/ShaderCacheService.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <core/util/DynamicModule.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

#include "GpuTestSupport.h"
#include "rdg/VulkanFramebufferCache.h"
#include "rdg/VulkanRenderPassCache.h"
#include <D3D12Device.h>
#include <VulkanDevice.h>
#include <array>
#include <common/FrameTransientPool.h>
#include <d3d12sdklayers.h>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace sky::aurora::gputest {
    namespace {
        struct SharedDeviceSlot {
            std::unique_ptr<DynamicModule>  module;
            std::unique_ptr<Instance::Impl> instance;
            Device                         *device = nullptr;

            void Reset()
            {
                if (device != nullptr) {
                    device->Shutdown();
                    delete device;
                    device = nullptr;
                }
                instance.reset();
                module.reset();
            }
        };

        struct ArtifactCacheKey {
            ShaderTarget       target = ShaderTarget::SPIRV;
            ShaderStageFlagBit stage  = ShaderStageFlagBit::VS;
            std::string        entry;
            std::string        source;

            bool operator==(const ArtifactCacheKey &) const = default;
        };

        struct ArtifactCacheKeyHash {
            size_t operator()(const ArtifactCacheKey &key) const noexcept
            {
                size_t h = std::hash<uint32_t>{}(static_cast<uint32_t>(key.target));
                h ^= std::hash<uint32_t>{}(static_cast<uint32_t>(key.stage)) + 0x9e3779b9u + (h << 6) + (h >> 2);
                h ^= std::hash<std::string>{}(key.entry) + 0x9e3779b9u + (h << 6) + (h >> 2);
                h ^= std::hash<std::string>{}(key.source) + 0x9e3779b9u + (h << 6) + (h >> 2);
                return h;
            }
        };

        std::mutex                                                                                      gSharedMutex;
        std::array<SharedDeviceSlot, 3>                                                                 gDeviceSlots;
        std::unordered_map<ArtifactCacheKey, std::shared_ptr<const ShaderStageArtifact>, ArtifactCacheKeyHash> gArtifactCache;

        size_t SlotIndex(API api, bool dynamicRendering) noexcept
        {
            if (api == API::DX12) {
                return 2;
            }
            return dynamicRendering ? 0 : 1;
        }
    } // namespace

    Device *AcquireSharedDevice(API api, bool dynamicRendering)
    {
        std::lock_guard lock(gSharedMutex);
        const size_t    index = SlotIndex(api, dynamicRendering);
        auto           &slot  = gDeviceSlots[index];
        if (slot.device == nullptr) {
            Instance::Descriptor desc{"GpuSubmissionSharedTest", "SkyEngine", true, api == API::DX12 ? API::DX12 : API::VULKAN};
            desc.vulkan.dynamicRendering = dynamicRendering;
            auto module                  = std::make_unique<DynamicModule>(api == API::DX12 ? "Aurora.DX12" : "Aurora.Vulkan");
            if (!module->Load()) {
                return nullptr;
            }
            const auto create = module->GetAddress<Instance::Impl *(*)()>("CreateInstance");
            if (create == nullptr) {
                return nullptr;
            }
            std::unique_ptr<Instance::Impl> instance(create());
            if (!instance || !instance->Init(desc)) {
                return nullptr;
            }
            Device *device = instance->CreateDevice(desc.device);
            if (device == nullptr) {
                return nullptr;
            }
            slot.module   = std::move(module);
            slot.instance = std::move(instance);
            slot.device   = device;
        }
        if (api == API::DX12) {
            ComPtr<ID3D12InfoQueue> queue;
            if (SUCCEEDED(static_cast<D3D12Device *>(slot.device)->GetNativeHandle()->QueryInterface(IID_PPV_ARGS(&queue)))) {
                queue->ClearStoredMessages();
            }
        }
        return slot.device;
    }

    void ReleaseSharedDevice(Device *device, bool checkDx12Errors)
    {
        if (device == nullptr) {
            return;
        }
        device->WaitIdle();
        if (device->GetAPI() == API::VULKAN) {
            auto &vk = *static_cast<VulkanDevice *>(device);
            vk.GetTransientPool().Reset();
            vk.SetTransientAliasingMode(TransientAliasingMode::HEAP);
            vk.GetFramePipelineCache().Reset();
            vk.GetFrameComputePipelineCache().Reset();
            vk.GetFramebufferCache().Reset();
            vk.GetRenderPassCache().Reset();
        } else if (device->GetAPI() == API::DX12) {
            auto &dx = *static_cast<D3D12Device *>(device);
            dx.GetTransientPool().Reset();
            dx.SetTransientAliasingMode(TransientAliasingMode::HEAP);
            dx.GetFramePipelineCache().Reset();
            dx.GetFrameComputePipelineCache().Reset();
            ComPtr<ID3D12InfoQueue> queue;
            if (SUCCEEDED(dx.GetNativeHandle()->QueryInterface(IID_PPV_ARGS(&queue)))) {
                if (checkDx12Errors) {
                    const UINT64 count = queue->GetNumStoredMessages();
                    for (UINT64 i = 0; i < count; ++i) {
                        SIZE_T size = 0;
                        queue->GetMessage(i, nullptr, &size);
                        std::vector<uint64_t> storage((size + sizeof(uint64_t) - 1) / sizeof(uint64_t));
                        auto                 *message = static_cast<D3D12_MESSAGE *>(static_cast<void *>(storage.data()));
                        if (SUCCEEDED(queue->GetMessage(i, message, &size))) {
                            EXPECT_GT(message->Severity, D3D12_MESSAGE_SEVERITY_ERROR) << message->pDescription;
                        }
                    }
                }
                queue->ClearStoredMessages();
            }
            if (FAILED(dx.GetNativeHandle()->GetDeviceRemovedReason())) {
                std::lock_guard lock(gSharedMutex);
                gDeviceSlots[2].Reset();
            }
        }
    }

    void ShutdownSharedDevices()
    {
        std::lock_guard lock(gSharedMutex);
        gArtifactCache.clear();
        for (auto &slot : gDeviceSlots) {
            slot.Reset();
        }
    }

    std::shared_ptr<const ShaderStageArtifact>
    CompileCachedGpuArtifact(ShaderTarget target, const std::string &source, ShaderStageFlagBit stage, const char *entry, std::string &error)
    {
        ArtifactCacheKey key{target, stage, entry ? entry : "", source};
        {
            std::lock_guard lock(gSharedMutex);
            if (const auto found = gArtifactCache.find(key); found != gArtifactCache.end()) {
                return found->second;
            }
        }
        ShaderCompilerSlang compiler;
        ShaderCompileDesc   descriptor{};
        descriptor.source = source;
        descriptor.entry  = key.entry;
        descriptor.stage  = stage;
        descriptor.target = target;
        ShaderCompileResult result;
        if (!compiler.Compile(descriptor, result)) {
            error = std::move(result.errorInfo);
            return {};
        }
        auto artifact = std::make_shared<const ShaderStageArtifact>(std::move(result));
        {
            std::lock_guard lock(gSharedMutex);
            auto [it, inserted] = gArtifactCache.emplace(std::move(key), artifact);
            return it->second;
        }
    }
} // namespace sky::aurora::gputest

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::aurora::ShaderCacheService::Get().SetMemoryOnlyCacheEnabled(true);
    sky::animation::RegisterSkeletonAssetTypes(sky::SerializationContext::Get());
    sky::aurora::RegisterAuroraAssetTypes(sky::SerializationContext::Get());
    sky::aurora::RegisterAuroraRuntimeTypes(sky::SerializationContext::Get());
    const int result = RUN_ALL_TESTS();
    sky::aurora::gputest::ShutdownSharedDevices();
    return result;
}
