//
// Created on 2026/04/02.
//

#pragma once

#include <aurora/rhi/Buffer.h>
#include <aurora/rhi/Device.h>

namespace sky::aurora {

    class MetalDevice;

    class MetalBuffer : public Buffer {
    public:
        explicit MetalBuffer(MetalDevice &dev);
        ~MetalBuffer() override;

        bool Init(const Descriptor &desc);
        bool InitAliased(TransientMemoryHeap &heap, void *mtlHeap, uint64_t offset, const Descriptor &desc);

        void *GetNativeHandle() const
        {
            return buffer;
        }

        const Device *GetDevice() const noexcept override;
        uint64_t      GetSize() const override
        {
            return descriptor.size;
        }
        const Descriptor &GetDescriptor() const override
        {
            return descriptor;
        }

        uint8_t *Map() override;
        void     UnMap() override
        {
        }

    private:
        MetalDevice           &device;
        void                  *buffer = nullptr;
        TransientMemoryHeapPtr owningHeap;
        Descriptor             descriptor;
    };

} // namespace sky::aurora
