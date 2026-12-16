//
// Created by blues on 2026/3/29.
//

#pragma once

#include <D3D12Buffer.h>
#include <D3D12CommandPool.h>
#include <D3D12DescriptorAllocator.h>
#include <D3D12Functions.h>
#include <D3D12Image.h>
#include <D3D12Queue.h>
#include <D3D12Sampler.h>

#include <aurora/rhi/Device.h>
#include <common/FrameObjectCache.h>

#include <D3D12MemAlloc.h>
#include <array>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

namespace sky::aurora {
    class FrameTransientPool;

    using Microsoft::WRL::ComPtr;

    class D3D12Device;
    class D3D12Instance;
    class D3D12BlitHelper;

    struct D3D12Context : ThreadContext {
        D3D12Context(D3D12Device &dev, QueueType queue);

        void OnAttach(uint32_t threadIndex) override;
        void OnDetach() override;

        D3D12Device                      &device;
        std::unique_ptr<D3D12CommandPool> pool;
    };
    class D3D12Device : public Device {
    public:
        explicit D3D12Device(D3D12Instance &inst);
        ~D3D12Device() override;

        Fence     *CreateFence(const Fence::Descriptor &desc) override;
        Semaphore *CreateSema(const Semaphore::Descriptor &desc) override;

        Buffer         *CreateBuffer(const Buffer::Descriptor &desc) override;
        Image          *CreateImage(const Image::Descriptor &desc) override;
        Sampler        *CreateSampler(const Sampler::Descriptor &desc) override;
        ResourceGroup  *CreateResourceGroup(const ResourceGroup::Descriptor &desc) override;
        DescriptorHeap *CreateDescriptorHeap(const DescriptorHeap::Descriptor &desc) override;
        SwapChain      *CreateSwapChain(const SwapChain::Descriptor &desc) override;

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

        D3D12Queue  *GetQueue(QueueType type) override;
        CommandPool *CreateCommandPool(QueueType type) override;

        const D3D12Functions &GetFunctions() const noexcept
        {
            return functions;
        }
        ID3D12Device *GetNativeHandle() const
        {
            return device.Get();
        }
        IDXGIAdapter1 *GetAdapter() const
        {
            return adapter.Get();
        }
        D3D12MA::Allocator *GetAllocator() const
        {
            return allocator.Get();
        }
        D3D12DescriptorAllocator *GetDescriptorAllocator() const
        {
            return descriptorAllocator.get();
        }
        IDXGIFactory4 *GetDXGIFactory() const;

        // Callers retain signatures through command execution; cache eviction only drops its own reference.
        std::variant<FrameError, ComPtr<ID3D12CommandSignature>> GetIndirectSignature(IndirectCommandKind kind, uint32_t stride);

        // Lazily-created built-in fullscreen blit pipeline (scaled BlitImage).
        D3D12BlitHelper *GetBlitHelper();

        FrameTransientPool &GetTransientPool() noexcept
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
        std::optional<FrameError>        CheckDepthResolveSupport() const;
        std::variant<FrameError, UINT>   CheckMultisampleQuality(DXGI_FORMAT format, UINT sampleCount) const;

    private:
        std::unique_ptr<FrameTransientPool> transientPool;
        FramePipelineCache                  pipelineCache;
        FrameComputePipelineCache           computePipelineCache;
        bool                                OnInit(const DeviceInit &init) override;
        void                                UpdateDeviceCaps() override;
        std::string                         GetDeviceInfo() const override;
        API                                 GetAPI() const override
        {
            return API::DX12;
        }
        void WaitIdle() const override;

        bool                           CreateDevice();
        bool                           CreateAllocator();
        bool                           CreateCommandQueues();
        static D3D12_COMMAND_LIST_TYPE ToCommandListType(QueueType type);

        D3D12Functions functions;
        D3D12Instance &instance;

        ComPtr<IDXGIAdapter1>      adapter;
        ComPtr<ID3D12Device>       device;
        ComPtr<D3D12MA::Allocator> allocator;

        std::unique_ptr<D3D12DescriptorAllocator> descriptorAllocator;
        std::unique_ptr<D3D12BlitHelper>          blitHelper;

        std::array<std::unique_ptr<D3D12Queue>, 3> queues; // by QueueType

        FrameObjectCache<uint64_t, ComPtr<ID3D12CommandSignature>> indirectSignatures;

        DXGI_ADAPTER_DESC1 adapterDesc = {};

        // Cached immutable device capabilities; bypassed automatically if a test hooks D3D12Functions.
        std::array<PixelFormatFeatureFlags, static_cast<size_t>(PixelFormat::MAX)> cachedFormatFeatures{};
        D3D12Functions                                                             cachedFunctions{};
        bool                                                                       hasCachedFormatFeatures = false;
        mutable std::mutex                                                         capabilityCacheMutex;
        mutable bool                                                               depthResolveProbed = false;
        mutable std::optional<FrameError>                                          cachedDepthResolveResult;
        mutable std::unordered_map<uint64_t, UINT>                                 multisampleQualityCache;
    };

} // namespace sky::aurora
