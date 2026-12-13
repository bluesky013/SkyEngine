#pragma once

#include <common/FrameContext.h>

namespace sky::aurora {
    class MetalDevice;

    class MetalDeviceFrameContext final : public BackendFrameContext {
    public:
        explicit MetalDeviceFrameContext(MetalDevice *device) : device(device) {}

        FrameDispatchResult Dispatch(std::unique_ptr<BackendCompiledFrame> &) override;

    private:
        BackendCompileResult     CompileGraph(const DeviceFrameLease &, std::shared_ptr<const FrozenFrameGraph>) override;
        FrameBufferStorageResult CreateFrameBuffer(const Buffer::Descriptor &) override;

        MetalDevice *device = nullptr;
    };

} // namespace sky::aurora
