//
// Created on 2026/04/02.
//

#pragma once

#include <MetalQueue.h>
#include <array>
#include <aurora/rhi/Device.h>
#include <common/FrameObjectCache.h>
#include <memory>

namespace sky::aurora {

    class MetalInstance;
    class MetalBlitHelper;
    class FrameTransientPool;

    struct MetalThreadContext : ThreadContext {
        MetalThreadContext() = default;
        ~MetalThreadContext() override;

        void OnAttach(uint32_t threadIndex) override;
        void OnDetach() override;

    private:
        void *poolToken = nullptr; // objc_autoreleasePoolPush token, ARC-safe
    };

    class MetalDevice : public Device {
    public:
        explicit MetalDevice(MetalInstance &inst);
        ~MetalDevice() override;

        Fence     *CreateFence(const Fence::Descriptor &desc) override;
        Semaphore *CreateSema(const Semaphore::Descriptor &desc) override;

        Buffer          *CreateBuffer(const Buffer::Descriptor &desc) override;
        Image           *CreateImage(const Image::Descriptor &desc) override;
        Sampler         *CreateSampler(const Sampler::Descriptor &desc) override;
        ResourceGroup   *CreateResourceGroup(const ResourceGroup::Descriptor &desc) override;
        DescriptorHeap  *CreateDescriptorHeap(const DescriptorHeap::Descriptor &desc) override
        {
            return nullptr;
        }
        SwapChain *CreateSwapChain(const SwapChain::Descriptor &desc) override;

        ShaderFunction   *CreateShaderFunction(const ShaderFunction::Descriptor &desc) override;
        Shader           *CreateShader(const Shader::Descriptor &desc) override;
        GraphicsPipeline *CreatePipelineState(const GraphicsPipeline::Descriptor &desc) override;
        ComputePipeline  *CreatePipelineState(const ComputePipeline::Descriptor &desc) override;

        PixelFormatFeatureFlags GetFormatFeatureFlags(PixelFormat format) const override;
        DeviceMemoryInfo        QueryMemoryInfo() const override;

        DeviceFrameContext *CreateFrameContext(const DeviceFrameContextInitInfo &info) override;
        DirectFrameContext *CreateDirectFrameContext(const DeviceFrameContextInitInfo &info) override;

        TransientMemoryRequirements GetTransientBufferMemoryRequirements(const Buffer::Descriptor &desc) const override;
        TransientMemoryRequirements GetTransientImageMemoryRequirements(const Image::Descriptor &desc) const override;
        TransientMemoryHeap        *CreateTransientHeap(TransientHeapClass heapClass, uint64_t size, uint64_t alignment, uint32_t memoryTypeBits) override;
        Buffer                     *CreateAliasingBuffer(TransientMemoryHeap &heap, uint64_t offset, const Buffer::Descriptor &desc) override;
        Image                      *CreateAliasingImage(TransientMemoryHeap &heap, uint64_t offset, const Image::Descriptor &desc) override;
        bool                        SetTransientAliasingMode(TransientAliasingMode mode) override;
        TransientAliasingMode       GetTransientAliasingMode() const override;

        Queue       *GetQueue(QueueType type) override;
        CommandPool *CreateCommandPool(QueueType type) override;

        void *GetNativeDevice() const
        {
            return metalDevice;
        }
        // GetCommandQueue returns the GRAPHICS queue's native handle (legacy
        // accessor; new code should go through GetQueue(QueueType::*)).
        void          *GetCommandQueue() const;
        MetalInstance &GetInstance() const
        {
            return instance;
        }

        // render-based blit / resolve-pass helper (Metal has no native
        // filtered blit or explicit resolve on the blit encoder)
        MetalBlitHelper *GetBlitHelper() const
        {
            return blitHelper.get();
        }
        FrameTransientPool &GetTransientPool() const
        {
            return *transientPool;
        }
        FramePipelineCache &GetFramePipelineCache() noexcept
        {
            return pipelineCache;
        }
        FrameComputePipelineCache &GetFrameComputePipelineCache() noexcept
        {
            return computePipelineCache;
        }

    private:
        bool        OnInit(const DeviceInit &init) override;
        void        UpdateDeviceCaps() override;
        std::string GetDeviceInfo() const override;
        API         GetAPI() const override
        {
            return API::METAL;
        }
        void WaitIdle() const override;

        MetalInstance &instance;
        void          *metalDevice = nullptr;

        std::array<std::unique_ptr<MetalQueue>, 3> queues; // by QueueType
        std::unique_ptr<MetalBlitHelper>           blitHelper;
        std::unique_ptr<FrameTransientPool>        transientPool;
        FramePipelineCache                         pipelineCache;
        FrameComputePipelineCache                  computePipelineCache;
    };

} // namespace sky::aurora
