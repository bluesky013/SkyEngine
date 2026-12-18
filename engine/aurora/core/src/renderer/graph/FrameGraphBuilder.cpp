#include "graph/FrameGraphBuilder.h"

#include <algorithm>
#include <aurora/renderer/IRenderFeature.h>
#include <core/environment/Singleton.h>
#include <mutex>

namespace sky::aurora {
    class FrameGraphIds : public Singleton<FrameGraphIds> {
    public:
        uint64_t Next()
        {
            std::lock_guard lock(mutex);
            return last == UINT64_MAX ? 0 : ++last;
        }

    private:
        std::mutex mutex;
        uint64_t   last = 0;
    };

#if SKY_ENABLE_RESOURCE_NAME
    const char *FrameGraphBuilder::InternName(const char *name)
    {
        if (!name || !*name)
            return nullptr;
        if (!debugNames)
            debugNames = std::make_shared<std::deque<std::string>>();
        debugNames->emplace_back(name);
        return debugNames->back().c_str();
    }
#endif

    std::variant<FrameError, GraphBufferHandle> FrameGraphBuilder::CreateTransient(Buffer::Descriptor descriptor) noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};
        if (!descriptor.size || !descriptor.usage)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        if (descriptor.memory != MemoryType::GPU_ONLY)
            return FrameError{FrameErrorCode::UNSUPPORTED};
        if (data.buffers.size() >= MAX_GRAPH_BUFFERS)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY};
        if (!id)
            id = FrameGraphIds::Get()->Next();
        if (!id)
            return FrameError{FrameErrorCode::INVALID_STATE};
#if SKY_ENABLE_RESOURCE_NAME
        descriptor.name = InternName(descriptor.name);
#endif
        FrameGraphBuffer buffer;
        buffer.size      = descriptor.size;
        buffer.transient = descriptor;
        const GraphBufferHandle handle{id, static_cast<uint32_t>(data.buffers.size())};
        data.buffers.push_back(std::move(buffer));
        return handle;
    }
    std::variant<FrameError, GraphImageHandle> FrameGraphBuilder::CreateTransient(Image::Descriptor descriptor) noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};
        if (!descriptor.extent.width || !descriptor.extent.height || !descriptor.mipLevels || !descriptor.arrayLayers || !descriptor.usage)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        if (descriptor.memory != MemoryType::GPU_ONLY || descriptor.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
            return FrameError{FrameErrorCode::UNSUPPORTED};
        if (data.images.size() >= MAX_GRAPH_IMAGES)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY};
        if (!id)
            id = FrameGraphIds::Get()->Next();
        if (!id)
            return FrameError{FrameErrorCode::INVALID_STATE};
#if SKY_ENABLE_RESOURCE_NAME
        descriptor.name = InternName(descriptor.name);
#endif
        FrameGraphImage image;
        image.descriptor = descriptor;
        image.final      = ImageLayout::GENERAL;
        image.transient  = true;
        const GraphImageHandle handle{id, static_cast<uint32_t>(data.images.size())};
        data.images.push_back(std::move(image));
        return handle;
    }
    std::variant<FrameError, GraphBufferHandle>
    FrameGraphBuilder::Import(BufferPtr buffer, CopyBufferState initial, CopyBufferState final, bool initialized) noexcept
    {
        const auto size = buffer ? buffer->GetSize() : 0;
        return Import(FrameGraphBuffer{std::move(buffer), size, initial, final, initialized});
    }
    std::variant<FrameError, GraphBufferHandle> FrameGraphBuilder::Import(FrameGraphBuffer buffer) noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};
        if (!buffer.buffer || buffer.transient || !buffer.size || buffer.size != buffer.buffer->GetSize() ||
            !IsValidFrameBufferState(buffer.initial) || !IsValidFrameBufferState(buffer.final))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        std::vector<BufferContentRange> contents;
        if (!buffer.initializedRanges.empty()) {
            auto resolved = ResolveInitializedBufferContents(buffer);
            if (std::holds_alternative<FrameError>(resolved))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid initialized buffer contents"};
            contents = std::move(std::get<std::vector<BufferContentRange>>(resolved));
        }

        if (!id)
            id = FrameGraphIds::Get()->Next();
        if (!id)
            return FrameError{FrameErrorCode::INVALID_STATE};
        for (uint32_t i = 0; i < data.buffers.size(); ++i) {
            const auto &existing = data.buffers[i];
            if (existing.buffer.Get() != buffer.buffer.Get())
                continue;
            if (existing.size != buffer.size || existing.initial != buffer.initial || existing.final != buffer.final)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            if (existing.initializedRanges.empty() && buffer.initializedRanges.empty()) {
                if (existing.initialized != buffer.initialized)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            } else {
                if (buffer.initialized)
                    contents.push_back({0, buffer.size});
                if (std::get<std::vector<BufferContentRange>>(ResolveInitializedBufferContents(existing)) != contents)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            }
            return GraphBufferHandle{id, i};
        }
        if (data.buffers.size() >= MAX_GRAPH_BUFFERS)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY};
        data.buffers.push_back(std::move(buffer));
        return GraphBufferHandle{id, static_cast<uint32_t>(data.buffers.size() - 1)};
    }
    std::variant<FrameError, GraphImageHandle> FrameGraphBuilder::Import(FrameGraphImage image) noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};
        if (!image.image || image.transient)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        const auto contents = ResolveInitializedImageContents(image);
        if (std::holds_alternative<FrameError>(contents))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid initialized image contents"};

        if (!id)
            id = FrameGraphIds::Get()->Next();
        if (!id)
            return FrameError{FrameErrorCode::INVALID_STATE};
        for (uint32_t i = 0; i < data.images.size(); ++i) {
            const auto &existing = data.images[i];
            if (existing.image.Get() != image.image.Get())
                continue;
            if (!existing.image.HasSameLifetime(image.image) || !IsSameImageStorage(existing.descriptor, image.descriptor) ||
                existing.initial != image.initial || existing.final != image.final ||
                std::get<ResolvedImageContents>(ResolveInitializedImageContents(existing)).ranges != std::get<ResolvedImageContents>(contents).ranges)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            return GraphImageHandle{id, i};
        }
        if (data.images.size() >= MAX_GRAPH_IMAGES)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY};
#if SKY_ENABLE_RESOURCE_NAME
        image.descriptor.name = InternName(image.descriptor.name);
#endif
        data.images.push_back(std::move(image));
        return GraphImageHandle{id, static_cast<uint32_t>(data.images.size() - 1)};
    }
    FrameOperationResult FrameGraphBuilder::Copy(BufferCopyPass pass) noexcept
    {
        return Add(pass);
    }
    bool FrameGraphBuilder::CanExtendTailBufferCopy(GraphBufferHandle source,
                                                    GraphBufferHandle destination,
                                                    uint64_t          sourceEnd,
                                                    uint64_t          destinationEnd) const noexcept
    {
        if (sealed || data.passes.empty())
            return false;
        const auto *copy = std::get_if<BufferCopyPass>(&data.passes.back());
        return copy && !copy->sideEffect && copy->source == source && copy->destination == destination &&
               copy->sourceOffset + copy->size == sourceEnd && copy->destinationOffset + copy->size == destinationEnd;
    }
    bool FrameGraphBuilder::TryExtendTailBufferCopy(GraphBufferHandle source,
                                                    GraphBufferHandle destination,
                                                    uint64_t          sourceEnd,
                                                    uint64_t          destinationEnd,
                                                    uint64_t          deltaSize) noexcept
    {
        if (!deltaSize || !CanExtendTailBufferCopy(source, destination, sourceEnd, destinationEnd))
            return false;
        auto &copy = std::get<BufferCopyPass>(data.passes.back());
        copy.size += deltaSize;
        return true;
    }
    FrameOperationResult FrameGraphBuilder::Copy(BufferImageCopyPass pass) noexcept
    {
        return Add(pass);
    }
    FrameOperationResult FrameGraphBuilder::Raster(FrameRasterPass pass) noexcept
    {
        return Add(std::move(pass));
    }
    FrameOperationResult FrameGraphBuilder::Fullscreen(FrameRasterPass pass) noexcept
    {
        if (auto error = ValidateFullscreenPass(pass))
            return std::move(*error);
        return Raster(std::move(pass));
    }
    FrameOperationResult FrameGraphBuilder::Compute(FrameComputePass pass) noexcept
    {
        return Add(std::move(pass));
    }
    FrameOperationResult FrameGraphBuilder::Custom(FrameCustomPass pass) noexcept
    {
        return Add(std::move(pass));
    }
    FrameOperationResult FrameGraphBuilder::ClearImage(ClearImagePass pass) noexcept
    {
        return Add(std::move(pass));
    }
    FrameOperationResult FrameGraphBuilder::Reset() noexcept
    {
        if (!retired.expired())
            return FrameError{FrameErrorCode::INVALID_STATE, "Frozen graph has active borrowers"};
        retired.reset();
        retained.clear();
#if SKY_ENABLE_RESOURCE_NAME
        debugNames.reset();
#endif
        data   = {};
        id     = 0;
        ++resetEpoch;
        sealed = false;
        return FrameOperationComplete{};
    }
    std::optional<FrameError> FrameGraphBuilder::CheckPassCapacity() const noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};
        if (data.passes.size() >= MAX_GRAPH_PASSES)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY};
        return {};
    }
    FrameOperationResult FrameGraphBuilder::Add(FrameGraphPass pass) noexcept
    {
        if (const auto error = CheckPassCapacity())
            return *error;
        data.passes.push_back(std::move(pass));
        return FrameOperationComplete{};
    }
    FrameOperationResult FrameGraphBuilder::Export(GraphBufferExport output) noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};
        if (data.exports.size() >= MAX_GRAPH_EXPORTS)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY};

        data.exports.push_back(output);
        return FrameOperationComplete{};
    }
    FrameOperationResult FrameGraphBuilder::KeepAlive(std::shared_ptr<const void> payload) noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};
        if (payload)
            retained.push_back(std::move(payload));
        return FrameOperationComplete{};
    }
    FrameOperationResult FrameGraphBuilder::Export(GraphImageHandle output) noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};
        if (std::ranges::find(data.imageExports, output) != data.imageExports.end())
            return FrameOperationComplete{};
        if (data.imageExports.size() >= MAX_GRAPH_EXPORTS)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY};

        data.imageExports.push_back(output);
        return FrameOperationComplete{};
    }
    std::variant<FrameError, std::shared_ptr<const FrozenFrameGraph>> FrameGraphBuilder::Freeze() noexcept
    {
        if (sealed)
            return FrameError{FrameErrorCode::INVALID_STATE};

        if (!id)
            id = FrameGraphIds::Get()->Next();
        if (!id)
            return FrameError{FrameErrorCode::INVALID_STATE};
#if SKY_ENABLE_RESOURCE_NAME
        if (debugNames)
            retained.push_back(debugNames);
#endif
        if (!retained.empty())
            data.payload = std::make_shared<const std::vector<std::shared_ptr<const void>>>(std::move(retained));
        auto graph = std::make_shared<const FrozenFrameGraph>(id, std::move(data));
        retired    = graph;
        sealed     = true;
        return graph;
    }
} // namespace sky::aurora
