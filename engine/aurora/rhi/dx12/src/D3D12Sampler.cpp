//
// Created on 2026/04/02.
//

#include <D3D12Sampler.h>

#include <D3D12Conversion.h>
#include <D3D12Device.h>
#include <core/logger/Logger.h>

static const char *TAG = "AuroraDX12";

namespace sky::aurora {
    const Device *D3D12Sampler::GetDevice() const noexcept
    {
        return &device;
    }

    D3D12Sampler::D3D12Sampler(D3D12Device &dev) : device(dev)
    {
    }

    bool D3D12Sampler::Init(const Descriptor &desc)
    {
        const bool anisotropyEnabled = desc.anisotropyEnable && device.GetCapability().anisotropyEnable;
        if (desc.anisotropyEnable && !anisotropyEnabled) {
            LOG_W(TAG, "sampler anisotropy requested but not supported by the current D3D12 device; falling back to anisotropy disabled");
        }

        samplerDesc.Filter         = FromFilter(desc.minFilter, desc.magFilter, desc.mipmapMode, anisotropyEnabled);
        samplerDesc.AddressU       = FromWrapMode(desc.addressModeU);
        samplerDesc.AddressV       = FromWrapMode(desc.addressModeV);
        samplerDesc.AddressW       = FromWrapMode(desc.addressModeW);
        samplerDesc.MipLODBias     = 0.f;
        samplerDesc.MaxAnisotropy  = anisotropyEnabled ? static_cast<UINT>(desc.maxAnisotropy) : 1U;
        samplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        samplerDesc.BorderColor[0] = 0.f;
        samplerDesc.BorderColor[1] = 0.f;
        samplerDesc.BorderColor[2] = 0.f;
        samplerDesc.BorderColor[3] = 0.f;
        samplerDesc.MinLOD         = desc.minLod;
        samplerDesc.MaxLOD         = desc.maxLod;

        descriptor                  = desc;
        descriptor.anisotropyEnable = anisotropyEnabled;
        descriptor.maxAnisotropy    = static_cast<float>(samplerDesc.MaxAnisotropy);
        return true;
    }

} // namespace sky::aurora
