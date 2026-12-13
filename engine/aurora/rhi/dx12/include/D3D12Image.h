//
// Created on 2026/04/02.
//

#pragma once

#include <aurora/rhi/Device.h>
#include <aurora/rhi/Image.h>

#include <D3D12MemAlloc.h>
#include <d3d12.h>
#include <wrl/client.h>

namespace sky::aurora {

    using Microsoft::WRL::ComPtr;

    class D3D12Device;

    class D3D12Image : public Image {
    public:
        const Device *GetDevice() const noexcept override;
        explicit D3D12Image(D3D12Device &dev);
        ~D3D12Image() override;

        bool     Init(const Descriptor &desc);
        bool     InitAliased(TransientMemoryHeap &heap, D3D12MA::Allocation *heapAllocation, uint64_t offset, const Descriptor &desc);
        uint64_t GetMipLayerCount() const noexcept override
        {
            return uint64_t(descriptor.mipLevels) * descriptor.arrayLayers;
        }
        const Descriptor &GetDescriptor() const noexcept override
        {
            return descriptor;
        }

        // Adopt an externally-owned resource (e.g. swapchain back buffer).
        void InitFromSwapChain(ComPtr<ID3D12Resource> res, DXGI_FORMAT fmt);

        ID3D12Resource *GetNativeHandle() const
        {
            return resource.Get();
        }
        DXGI_FORMAT GetDxgiFormat() const
        {
            return dxgiFormat;
        }
        PixelFormat GetPixelFormat() const
        {
            return pixelFormat;
        }
        uint32_t GetMipLevels() const
        {
            return mipLevels;
        }

        // Write a shader-resource / unordered-access view into a CPU descriptor.
        void CreateSRV(D3D12_CPU_DESCRIPTOR_HANDLE handle) const;
        void CreateUAV(D3D12_CPU_DESCRIPTOR_HANDLE handle) const;

        // Render-target / depth-stencil views for a subresource range.
        void CreateRTV(D3D12_CPU_DESCRIPTOR_HANDLE handle, const ImageSubRange &range) const;
        void CreateDSV(D3D12_CPU_DESCRIPTOR_HANDLE handle, const ImageSubRange &range, bool readOnly = false) const;

    private:
        Descriptor                  descriptor;
        D3D12Device                &device;
        ComPtr<ID3D12Resource>      resource;
        ComPtr<D3D12MA::Allocation> allocation;
        TransientMemoryHeapPtr      owningHeap;
        DXGI_FORMAT                 dxgiFormat  = DXGI_FORMAT_UNKNOWN;
        PixelFormat                 pixelFormat = PixelFormat::UNDEFINED;
        uint32_t                    mipLevels   = 1;
        ImageType                   imageType   = ImageType::IMAGE_2D;
        uint32_t                    arrayLayers = 1;
        uint32_t                    depth       = 1;
        SampleCount                 samples     = SampleCount::X1;
    };

} // namespace sky::aurora
