//
// Created by Zach Lee on 2026/3/30.
//

#pragma once

#include <aurora/rhi/Core.h>
#include <aurora/rhi/Resource.h>
#include <core/template/ReferenceObject.h>

namespace sky::aurora {
    class Device;

    class Sampler : public RefObject, public IDelayReleaseResource {
    public:
        virtual const Device *GetDevice() const noexcept
        {
            return nullptr;
        }
        struct Descriptor {
            Filter    magFilter        = Filter::LINEAR;
            Filter    minFilter        = Filter::LINEAR;
            MipFilter mipmapMode       = MipFilter::LINEAR;
            WrapMode  addressModeU     = WrapMode::REPEAT;
            WrapMode  addressModeV     = WrapMode::REPEAT;
            WrapMode  addressModeW     = WrapMode::REPEAT;
            float     minLod           = 0.f;
            float     maxLod           = 1000.f;
            float     maxAnisotropy    = 1.f;
            bool      anisotropyEnable = false;
        };
        virtual const Descriptor *GetDescriptor() const noexcept
        {
            return nullptr;
        }

        Sampler()           = default;
        ~Sampler() override = default;
    };

    using SamplerPtr = CounterPtr<Sampler>;

} // namespace sky::aurora
