//
// Created by blues on 2026/3/29.
//

#pragma once

#include <aurora/rhi/Buffer.h>
#include <aurora/rhi/CommandBuffer.h>
#include <aurora/rhi/Core.h>
#include <aurora/rhi/DescriptorEncoder.h>
#include <aurora/rhi/DescriptorHeap.h>
#include <aurora/rhi/Encoder.h>
#include <aurora/rhi/Fence.h>
#include <aurora/rhi/Image.h>
#include <aurora/rhi/PipelineState.h>
#include <aurora/rhi/Queue.h>
#include <aurora/rhi/ResourceGroup.h>
#include <aurora/rhi/Sampler.h>
#include <aurora/rhi/Semaphore.h>
#include <aurora/rhi/Shader.h>
#include <aurora/rhi/SubmitInfo.h>
#include <aurora/rhi/SwapChain.h>
#include <core/async/ThreadPool.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sky::aurora {

    class DeviceFrameContext;
    class DirectFrameContext;
    struct DeviceFrameContextInitInfo;

    struct DeviceInit {
        static constexpr uint64_t MAX_TRANSIENT_POOL_BYTES = 4ull * 1024 * 1024 * 1024;
        uint32_t                  parallelContextNum       = 1;
        // Device-wide logical buffer/texel bytes, including backing still borrowed by GPU work.
        uint64_t transientPoolBytes = 256ull * 1024 * 1024;
    };

    struct DeviceCapability {
        uint32_t maxThreads = 1;

        uint32_t minUniformBufferOffsetAlignment = 256;
        uint32_t minStorageBufferOffsetAlignment = 4;

        bool anisotropyEnable = false;
        bool isUMA            = false;

        // Clip-space Y axis of the backend's NDC:
        //   true  -> +Y points down (Vulkan; NDC origin top-left)
        //   false -> +Y points up   (D3D12 / Metal; NDC origin bottom-left)
        // Projection builders authored for a +Y-up convention must flip Y when
        // this is true. The backend fills it in UpdateDeviceCaps().
        bool clipSpaceYDown = false;
    };

    class Device {
    public:
        Device()          = default;
        virtual ~Device() = default;

        bool Init(const DeviceInit &init = {});
        void Shutdown();

        virtual std::string GetDeviceInfo() const
        {
            return "";
        }

        // Active RHI backend of this device.
        virtual API GetAPI() const = 0;

        virtual void WaitIdle() const = 0;

        // sync object
        virtual Fence     *CreateFence(const Fence::Descriptor &desc)    = 0;
        virtual Semaphore *CreateSema(const Semaphore::Descriptor &desc) = 0;

        // hardware resource
        virtual Buffer              *CreateBuffer(const Buffer::Descriptor &desc)                           = 0;
        virtual Image               *CreateImage(const Image::Descriptor &desc)                             = 0;
        virtual Sampler             *CreateSampler(const Sampler::Descriptor &desc)                         = 0;
        virtual ResourceGroup       *CreateResourceGroup(const ResourceGroup::Descriptor &desc)              = 0;
        virtual DescriptorHeap      *CreateDescriptorHeap(const DescriptorHeap::Descriptor &desc)            = 0;
        virtual SwapChain           *CreateSwapChain(const SwapChain::Descriptor &desc)                     = 0;

        // layout object
        virtual ShaderFunction   *CreateShaderFunction(const ShaderFunction::Descriptor &desc)  = 0;
        virtual Shader           *CreateShader(const Shader::Descriptor &desc)                  = 0;
        virtual GraphicsPipeline *CreatePipelineState(const GraphicsPipeline::Descriptor &desc) = 0;
        virtual ComputePipeline  *CreatePipelineState(const ComputePipeline::Descriptor &desc)  = 0;

        virtual PixelFormatFeatureFlags GetFormatFeatureFlags(PixelFormat format) const = 0;

        virtual DeviceFrameContext *CreateFrameContext(const DeviceFrameContextInitInfo &info) = 0;
        virtual DirectFrameContext *CreateDirectFrameContext(const DeviceFrameContextInitInfo &info) = 0;

        // queue
        virtual Queue *GetQueue(QueueType type) = 0;

        // command pool
        virtual CommandPool *CreateCommandPool(QueueType type) = 0;

        const DeviceCapability &GetCapability() const
        {
            return capability;
        }

        const DeviceFeature &GetFeature() const
        {
            return feature;
        }

    protected:
        virtual bool OnInit(const DeviceInit &init) = 0;
        virtual void UpdateDeviceCaps()             = 0;

        DeviceCapability capability;
        DeviceFeature    feature;
    };

} // namespace sky::aurora
