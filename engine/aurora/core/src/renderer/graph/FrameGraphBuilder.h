#pragma once

#include <aurora/rdg/FrozenFrameGraph.h>
#include <deque>
#include <string>

namespace sky::aurora {

    class FrameGraphBuilder {
    public:
        FrameGraphBuilder() = default;
        uint64_t GetId() const noexcept
        {
            return id;
        }
        uint64_t GetResetEpoch() const noexcept
        {
            return resetEpoch;
        }
        bool IsSealed() const noexcept
        {
            return sealed;
        }
        uint32_t GetPassCount() const noexcept
        {
            return static_cast<uint32_t>(data.passes.size());
        }
        std::optional<FrameError>        CheckPassCapacity() const noexcept;
        std::optional<Image::Descriptor> GetImageDescriptor(GraphImageHandle image) const noexcept
        {
            if (image.graph != id || image.index >= data.images.size())
                return {};
            return data.images[image.index].descriptor;
        }
        bool IsTransientImage(GraphImageHandle image) const noexcept
        {
            return image.graph == id && image.index < data.images.size() && data.images[image.index].transient;
        }
        FrameGraphBuilder(const FrameGraphBuilder &)                                     = delete;
        FrameGraphBuilder                          &operator=(const FrameGraphBuilder &) = delete;
        std::variant<FrameError, GraphBufferHandle> Import(BufferPtr, CopyBufferState initial, CopyBufferState final, bool initialized) noexcept;
        std::variant<FrameError, GraphBufferHandle> Import(FrameGraphBuffer buffer) noexcept;
        std::variant<FrameError, GraphImageHandle>  Import(FrameGraphImage image) noexcept;
        std::variant<FrameError, GraphBufferHandle> CreateTransient(Buffer::Descriptor descriptor) noexcept;
        std::variant<FrameError, GraphImageHandle>  CreateTransient(Image::Descriptor descriptor) noexcept;
        FrameOperationResult                        Copy(BufferCopyPass pass) noexcept;
        bool                                        CanExtendTailBufferCopy(GraphBufferHandle source,
                                                                            GraphBufferHandle destination,
                                                                            uint64_t          sourceEnd,
                                                                            uint64_t          destinationEnd) const noexcept;
        bool                                        TryExtendTailBufferCopy(GraphBufferHandle source,
                                                                            GraphBufferHandle destination,
                                                                            uint64_t          sourceEnd,
                                                                            uint64_t          destinationEnd,
                                                                            uint64_t          deltaSize) noexcept;
        FrameOperationResult                        Copy(BufferImageCopyPass pass) noexcept;
        FrameOperationResult                        Raster(FrameRasterPass pass) noexcept;
        FrameOperationResult                        Fullscreen(FrameRasterPass pass) noexcept;
        // Compute/Custom declarations are validated by Compile; keep buffer/image order stable.
        FrameOperationResult                                              Compute(FrameComputePass pass) noexcept;
        FrameOperationResult                                              Custom(FrameCustomPass pass) noexcept;
        FrameOperationResult                                              ClearImage(ClearImagePass pass) noexcept;
        FrameOperationResult                                              Reset() noexcept;
        FrameOperationResult                                              Export(GraphBufferExport output) noexcept;
        FrameOperationResult                                              Export(GraphImageHandle output) noexcept;
        FrameOperationResult                                              KeepAlive(std::shared_ptr<const void> payload) noexcept;
        std::variant<FrameError, std::shared_ptr<const FrozenFrameGraph>> Freeze() noexcept;

    private:
        FrameOperationResult                  Add(FrameGraphPass pass) noexcept;
#if SKY_ENABLE_RESOURCE_NAME
        const char                           *InternName(const char *name);
        std::shared_ptr<std::deque<std::string>> debugNames;
#endif
        uint64_t                              id         = 0;
        uint64_t                              resetEpoch = 0;
        bool                                  sealed     = false;
        FrameGraphData                        data;
        std::weak_ptr<const FrozenFrameGraph> retired;
        std::vector<std::shared_ptr<const void>> retained;
    };
} // namespace sky::aurora
