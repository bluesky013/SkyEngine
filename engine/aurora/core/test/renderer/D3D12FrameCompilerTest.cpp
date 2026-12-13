//
// Created on 2026/10/15.
//

#include "rdg/D3D12FrameCompiler.h"

#include "GpuTestSupport.h"
#include "graph/FrameGraphBuilder.h"
#include <D3D12Device.h>
#include <algorithm>
#include <atomic>
#include <aurora/rdg/FrameBindings.h>
#include <condition_variable>
#include <core/util/DynamicModule.h>
#include <d3d12sdklayers.h>
#include <future>
#include <map>
#include <set>
#include <span>

namespace {
    struct DxProbe {
        enum class Fault { NONE, ALLOCATOR, LIST, RESET_ALLOCATOR, BEGIN, END, PIPELINE, COMPUTE_PIPELINE, TARGETS };
        struct List {
            std::thread::id owner;
            bool            recording = false;
            uint32_t        first     = UINT32_MAX;
        };
        explicit DxProbe(D3D12Device &device) : fn(const_cast<D3D12Functions &>(device.GetFunctions())), saved(fn)
        {
            active                    = this;
            fn.createAllocator        = CreateAllocator;
            fn.createList             = CreateList;
            fn.resetAllocator         = ResetAllocator;
            fn.resetList              = Begin;
            fn.closeList              = End;
            fn.draw                   = Draw;
            fn.execute                = Execute;
            fn.signal                 = Signal;
            fn.completed              = Completed;
            fn.createGraphicsPipeline = Pipeline;
            fn.createComputePipeline  = ComputePipeline;
            fn.createDescriptorHeap   = Targets;
        }
        ~DxProbe()
        {
            fn     = saved;
            active = nullptr;
        }
        bool Fail(Fault point)
        {
            return fault == point && !injected.exchange(true);
        }
        static HRESULT CreateAllocator(ID3D12Device *device, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator **out)
        {
            if (active->Fail(Fault::ALLOCATOR))
                return E_OUTOFMEMORY;
            const auto result = active->saved.createAllocator(device, type, out);
            if (SUCCEEDED(result)) {
                std::lock_guard lock(active->mutex);
                active->allocators[*out] = std::this_thread::get_id();
            }
            return result;
        }
        static HRESULT
        CreateList(ID3D12Device *device, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator *allocator, ID3D12GraphicsCommandList **out)
        {
            if (active->Fail(Fault::LIST))
                return E_OUTOFMEMORY;
            const auto result = active->saved.createList(device, type, allocator, out);
            if (SUCCEEDED(result)) {
                std::lock_guard lock(active->mutex);
                ++active->createdLists;
                active->lists[*out] = {};
            }
            return result;
        }
        static HRESULT ResetAllocator(ID3D12CommandAllocator *allocator)
        {
            {
                std::lock_guard lock(active->mutex);
                EXPECT_FALSE(active->protectedAllocators.contains(allocator));
                if (active->allocators.contains(allocator))
                    EXPECT_EQ(active->allocators[allocator], std::this_thread::get_id());
                ++active->resets;
            }
            return std::this_thread::get_id() != active->coordinator && active->Fail(Fault::RESET_ALLOCATOR)
                       ? E_OUTOFMEMORY
                       : active->saved.resetAllocator(allocator);
        }
        static HRESULT Begin(ID3D12GraphicsCommandList *list, ID3D12CommandAllocator *allocator)
        {
            if (active->Fail(Fault::BEGIN))
                return E_OUTOFMEMORY;
            const auto result = active->saved.resetList(list, allocator);
            if (FAILED(result))
                return result;
            std::unique_lock lock(active->mutex);
            auto            &entry = active->lists[list];
            EXPECT_FALSE(entry.recording);
            entry = {std::this_thread::get_id(), true, UINT32_MAX};
            ++active->concurrent;
            active->maximum = std::max(active->maximum, active->concurrent);
            active->threads.insert(entry.owner);
            ++active->begun;
            active->cv.notify_all();
            if (active->gateBegins && active->begun <= 2)
                EXPECT_TRUE(active->cv.wait_for(lock, 5s, [] { return active->begun >= 2 || active->released; }));
            return result;
        }
        static void Draw(ID3D12GraphicsCommandList *list, UINT vertices, UINT instances, UINT firstVertex, UINT firstInstance)
        {
            {
                std::unique_lock lock(active->mutex);
                auto            &entry = active->lists[list];
                EXPECT_TRUE(entry.recording);
                EXPECT_EQ(entry.owner, std::this_thread::get_id());
                if (entry.first == UINT32_MAX)
                    entry.first = firstInstance;
                if (active->delayFirst && firstInstance == 0)
                    EXPECT_TRUE(active->cv.wait_for(lock, 5s, [] { return active->finished > 0 || active->released; }));
            }
            active->saved.draw(list, vertices, instances, firstVertex, firstInstance);
        }
        static HRESULT End(ID3D12GraphicsCommandList *list)
        {
            std::unique_lock lock(active->mutex);
            auto            &entry = active->lists[list];
            if (!entry.recording)
                return active->saved.closeList(list);
            EXPECT_EQ(entry.owner, std::this_thread::get_id());
            if (active->holdEnd && entry.first != 0) {
                ++active->held;
                active->cv.notify_all();
                EXPECT_TRUE(active->cv.wait_for(lock, 5s, [] { return active->released; }));
            }
            HRESULT failure = S_OK;
            if (active->endFailures.contains(entry.first))
                failure = active->endFailures[entry.first];
            else if (active->Fail(Fault::END))
                failure = E_OUTOFMEMORY;
            entry.recording = false;
            --active->concurrent;
            ++active->finished;
            active->finishOrder.push_back(entry.first);
            active->cv.notify_all();
            lock.unlock();
            return FAILED(failure) ? failure : active->saved.closeList(list);
        }
        static void Execute(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists)
        {
            std::lock_guard lock(active->mutex);
            EXPECT_EQ(active->concurrent, 0u);
            EXPECT_EQ(std::this_thread::get_id(), active->coordinator);
            ++active->submits;
            active->order.clear();
            for (UINT i = 0; i < count; ++i)
                active->order.push_back(active->lists[static_cast<ID3D12GraphicsCommandList *>(lists[i])].first);
            active->saved.execute(queue, count, lists);
        }
        static HRESULT Signal(ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value)
        {
            std::unique_lock lock(active->mutex);
            if (active->holdIdle) {
                EXPECT_EQ(active->concurrent, 0u);
                active->idleEntered = true;
                active->cv.notify_all();
                EXPECT_TRUE(active->cv.wait_for(lock, 5s, [] { return active->releaseIdle; }));
            }
            if (active->failSignal) {
                active->failSignal = false;
                return E_OUTOFMEMORY;
            }
            return active->saved.signal(queue, fence, value);
        }
        static UINT64 Completed(ID3D12Fence *fence)
        {
            return active->queryOverride ? active->queryValue : active->saved.completed(fence);
        }
        static HRESULT Pipeline(ID3D12Device *device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, ID3D12PipelineState **out)
        {
            return active->Fail(Fault::PIPELINE) ? active->compileFailure : active->saved.createGraphicsPipeline(device, desc, out);
        }
        static HRESULT ComputePipeline(ID3D12Device *device, const D3D12_COMPUTE_PIPELINE_STATE_DESC *desc, ID3D12PipelineState **out)
        {
            ++active->computePipelines;
            return active->Fail(Fault::COMPUTE_PIPELINE) ? active->compileFailure : active->saved.createComputePipeline(device, desc, out);
        }
        static HRESULT Targets(ID3D12Device *device, const D3D12_DESCRIPTOR_HEAP_DESC *desc, ID3D12DescriptorHeap **out)
        {
            return active->Fail(Fault::TARGETS) ? active->compileFailure : active->saved.createDescriptorHeap(device, desc, out);
        }
        void Release()
        {
            std::lock_guard lock(mutex);
            released = true;
            cv.notify_all();
        }
        D3D12Functions                                     &fn;
        D3D12Functions                                      saved;
        static inline DxProbe                              *active      = nullptr;
        const std::thread::id                               coordinator = std::this_thread::get_id();
        std::mutex                                          mutex;
        std::condition_variable                             cv;
        std::map<ID3D12GraphicsCommandList *, List>         lists;
        std::map<ID3D12CommandAllocator *, std::thread::id> allocators;
        std::set<ID3D12CommandAllocator *>                  protectedAllocators;
        std::set<std::thread::id>                           threads;
        std::map<uint32_t, HRESULT>                         endFailures;
        std::vector<uint32_t>                               finishOrder, order;
        Fault                                               fault          = Fault::NONE;
        HRESULT                                             compileFailure = E_OUTOFMEMORY;
        std::atomic_bool                                    injected{false};
        uint32_t concurrent = 0, maximum = 0, begun = 0, finished = 0, held = 0, submits = 0, createdLists = 0, resets = 0;
        uint32_t                                            computePipelines = 0;
        bool     gateBegins = false, delayFirst = false, holdEnd = false, released = false;
        bool     failSignal = false, queryOverride = false, holdIdle = false, idleEntered = false, releaseIdle = false;
        UINT64   queryValue = 0;
    };

    class D3D12CustomComputeEncoder final : public FrameCustomPassEncoder {
    public:
        ComputePipeline     *pipeline = nullptr;
        ResourceGroup       *group    = nullptr;
        FrameOperationResult Encode(FrameCustomPassContext &context) const noexcept override
        {
            auto encoder = context.command.CreateComputeEncoder();
            encoder->BindPipeline(pipeline);
            encoder->BindResourceGroup(0, group);
            encoder->Dispatch(4, 1, 1);
            return FrameOperationComplete{};
        }
    };
    class D3D12FrameCompilerTest : public testing::Test {
    protected:
        void SetUp() override
        {
            Instance::Get()->Init({"D3D12FrameCompilerTest", "SkyEngine", true, API::DX12});
            device = static_cast<D3D12Device *>(Instance::Get()->GetDevice());
            ASSERT_TRUE(device);
            ASSERT_TRUE(SUCCEEDED(device->GetNativeHandle()->QueryInterface(IID_PPV_ARGS(&debug))));
            debug->ClearStoredMessages();
            ResetContext(2);
        }
        void TearDown() override
        {
            context.reset();
            device->GetQueue(QueueType::GRAPHICS)->WaitIdle();
            for (UINT64 i = 0; i < debug->GetNumStoredMessages(); ++i) {
                SIZE_T size = 0;
                debug->GetMessage(i, nullptr, &size);
                std::vector<char> bytes(size);
                auto             *message = reinterpret_cast<D3D12_MESSAGE *>(bytes.data());
                if (SUCCEEDED(debug->GetMessage(i, message, &size)))
                    EXPECT_GT(message->Severity, D3D12_MESSAGE_SEVERITY_ERROR) << message->pDescription;
            }
            debug.Reset();
            Instance::Destroy();
        }
        void ResetContext(uint32_t workers, uint32_t slots = 2, uint32_t budget = 32)
        {
            context.reset(device->CreateFrameContext({slots, workers, 101, budget}));
            ASSERT_TRUE(context);
        }
        ShaderPtr ShaderOf(bool green = false)
        {
            const auto vs = CompileGpuFunction(*device, kGpuFullscreenSource, ShaderStageFlagBit::VS, "VSMain");
            const auto fs = CompileGpuFunction(*device, kGpuFullscreenSource, ShaderStageFlagBit::FS, green ? "Green" : "Red");
            if (!vs || !fs)
                return {};
            Shader::Descriptor descriptor{};
            descriptor.vs = vs.Get();
            descriptor.ps = fs.Get();
            return ShaderPtr(device->CreateShader(descriptor));
        }
        FrameGraphImage ImageOf()
        {
            FrameGraphImage image;
            image.descriptor.format = PixelFormat::RGBA8_UNORM;
            image.descriptor.extent = {8, 8, 1};
            image.descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC | ImageUsageFlagBit::TRANSFER_DST;
            image.image             = ImagePtr(device->CreateImage(image.descriptor));
            return image;
        }
        BufferPtr BufferOf(bool upload, uint64_t size = 256)
        {
            Buffer::Descriptor desc;
            desc.size   = size;
            desc.memory = upload ? MemoryType::CPU_TO_GPU : MemoryType::GPU_TO_CPU;
            desc.usage  = upload ? BufferUsageFlagBit::TRANSFER_SRC : BufferUsageFlagBit::TRANSFER_DST;
            return BufferPtr(device->CreateBuffer(desc));
        }
        struct CopyPatch {
            BufferImageCopy region;
            uint8_t         seed = 0;
        };
        struct CopyRoundTrip {
            std::shared_ptr<const FrozenFrameGraph> graph;
            BufferPtr                               readback;
            std::vector<uint8_t>                    expected;
        };
        static BufferImageCopy CopyRegion(
            uint32_t width, uint32_t height, uint64_t offset, uint32_t pitch, uint32_t level = 0, uint32_t layer = 0, int32_t x = 0, int32_t y = 0)
        {
            BufferImageCopy region{};
            region.bufferOffset       = offset;
            region.bufferRowLength    = pitch / 4;
            region.subRange.level     = level;
            region.subRange.baseLayer = layer;
            region.subRange.layers    = 1;
            region.imageOffset        = {x, y, 0};
            region.imageExtent        = {width, height, 1};
            return region;
        }
        void BuildCopyRoundTrip(CopyRoundTrip                   &result,
                                Image::Descriptor                descriptor,
                                std::span<const CopyPatch>       uploads,
                                std::span<const BufferImageCopy> reads)
        {
            const auto end = [](const BufferImageCopy &region) {
                return region.bufferOffset + uint64_t{region.imageExtent.height - 1} * region.bufferRowLength * 4 +
                       uint64_t{region.imageExtent.width} * 4;
            };
            uint64_t sourceBytes = 0, targetBytes = 0;
            for (const auto &patch : uploads)
                sourceBytes = std::max(sourceBytes, end(patch.region));
            for (const auto &region : reads)
                targetBytes = std::max(targetBytes, end(region));
            sourceBytes += 64;
            targetBytes += 64;
            const auto source = BufferOf(true, sourceBytes);
            const auto guards = BufferOf(true, targetBytes);
            result.readback   = BufferOf(false, targetBytes);
            ASSERT_TRUE(source);
            ASSERT_TRUE(guards);
            ASSERT_TRUE(result.readback);
            auto *sourceData = source->Map();
            ASSERT_TRUE(sourceData);
            std::fill_n(sourceData, sourceBytes, uint8_t{0xA5});
            std::vector<std::vector<uint8_t>> imageBytes(descriptor.mipLevels * descriptor.arrayLayers);
            for (uint32_t layer = 0; layer < descriptor.arrayLayers; ++layer)
                for (uint32_t level = 0; level < descriptor.mipLevels; ++level)
                    imageBytes[layer * descriptor.mipLevels + level].resize(uint64_t{std::max(1u, descriptor.extent.width >> level)} *
                                                                            std::max(1u, descriptor.extent.height >> level) * 4);
            for (const auto &patch : uploads) {
                const auto    &region = patch.region;
                const uint32_t width  = std::max(1u, descriptor.extent.width >> region.subRange.level);
                auto          &pixels = imageBytes[region.subRange.baseLayer * descriptor.mipLevels + region.subRange.level];
                for (uint32_t y = 0; y < region.imageExtent.height; ++y)
                    for (uint32_t x = 0; x < region.imageExtent.width; ++x)
                        for (uint32_t channel = 0; channel < 4; ++channel) {
                            const auto value = static_cast<uint8_t>((patch.seed + x * 13 + y * 37 + channel * 61) % 251);
                            sourceData[region.bufferOffset + uint64_t{y} * region.bufferRowLength * 4 + x * 4 + channel]  = value;
                            pixels[(uint64_t{y + region.imageOffset.y} * width + x + region.imageOffset.x) * 4 + channel] = value;
                        }
            }
            source->UnMap();
            auto *guardData = guards->Map();
            ASSERT_TRUE(guardData);
            std::fill_n(guardData, targetBytes, uint8_t{0xCD});
            guards->UnMap();
            result.expected.assign(targetBytes, 0xCD);
            for (const auto &region : reads) {
                const uint32_t width  = std::max(1u, descriptor.extent.width >> region.subRange.level);
                const auto    &pixels = imageBytes[region.subRange.baseLayer * descriptor.mipLevels + region.subRange.level];
                for (uint32_t y = 0; y < region.imageExtent.height; ++y)
                    std::copy_n(pixels.data() + (uint64_t{y + region.imageOffset.y} * width + region.imageOffset.x) * 4, region.imageExtent.width * 4,
                                result.expected.data() + region.bufferOffset + uint64_t{y} * region.bufferRowLength * 4);
            }
            descriptor.format = PixelFormat::RGBA8_UNORM;
            descriptor.usage  = ImageUsageFlagBit::TRANSFER_SRC | ImageUsageFlagBit::TRANSFER_DST;
            FrameGraphImage image;
            image.descriptor = descriptor;
            image.image      = ImagePtr(device->CreateImage(descriptor));
            ASSERT_TRUE(image.image);
            FrameGraphBuilder builder;
            const auto        imageHandle = std::get<GraphImageHandle>(builder.Import(image));
            const auto from = std::get<GraphBufferHandle>(builder.Import(source, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true));
            const auto guardHandle =
                std::get<GraphBufferHandle>(builder.Import(guards, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true));
            const auto target =
                std::get<GraphBufferHandle>(builder.Import(result.readback, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(BufferCopyPass{guardHandle, target, 0, 0, targetBytes})));
            for (const auto &patch : uploads)
                ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
                    builder.Copy(BufferImageCopyPass{from, imageHandle, patch.region, ImageCopyDirection::BUFFER_TO_IMAGE})));
            for (const auto &region : reads)
                ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
                    builder.Copy(BufferImageCopyPass{target, imageHandle, region, ImageCopyDirection::IMAGE_TO_BUFFER})));
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{target, 0, targetBytes})));
            auto frozen = builder.Freeze();
            if (const auto *error = std::get_if<FrameError>(&frozen))
                FAIL() << error->message;
            result.graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(std::move(frozen));
        }
        static void ExpectCopyBytes(const CopyRoundTrip &result)
        {
            const auto *bytes = result.readback->Map();
            ASSERT_TRUE(bytes);
            const auto mismatch = std::mismatch(result.expected.begin(), result.expected.end(), bytes);
            if (mismatch.first != result.expected.end())
                ADD_FAILURE() << "Byte " << std::distance(result.expected.begin(), mismatch.first) << ": expected " << uint32_t{*mismatch.first}
                              << ", got " << uint32_t{*mismatch.second};
            result.readback->UnMap();
        }
        static std::vector<const D3D12ImageCopyStep *> ImageCopies(const D3D12CompiledFrame &frame)
        {
            std::vector<const D3D12ImageCopyStep *> copies;
            for (const auto &task : frame.encoder->tasks)
                if (const auto *copy = std::get_if<D3D12ImageCopyStep>(&task.operation))
                    copies.push_back(copy);
            return copies;
        }
        BufferPtr StorageBufferOf()
        {
            Buffer::Descriptor desc;
            desc.size   = 64;
            desc.memory = MemoryType::GPU_ONLY;
            desc.usage  = BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_SRC;
            return BufferPtr(device->CreateBuffer(desc));
        }
        ShaderPtr ComputeShaderOf(bool accumulate = false)
        {
            const auto         cs = CompileGpuFunction(*device, kGpuComputeSource, ShaderStageFlagBit::CS, accumulate ? "Accumulate" : "CSMain");
            Shader::Descriptor descriptor{};
            descriptor.cs = cs.Get();
            return cs ? ShaderPtr(device->CreateShader(descriptor)) : ShaderPtr{};
        }
        FrameGraphImage StorageImageOf()
        {
            FrameGraphImage image;
            image.descriptor.format = PixelFormat::RGBA8_UNORM;
            image.descriptor.extent = {8, 8, 1};
            image.descriptor.usage  = ImageUsageFlagBit::STORAGE | ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::TRANSFER_SRC;
            image.image             = ImagePtr(device->CreateImage(image.descriptor));
            return image;
        }
        ShaderPtr ComputeImageShaderOf()
        {
            const auto         cs = CompileGpuFunction(*device, kGpuComputeImageSource, ShaderStageFlagBit::CS, "CSMain");
            Shader::Descriptor descriptor{};
            descriptor.cs = cs.Get();
            return cs ? ShaderPtr(device->CreateShader(descriptor)) : ShaderPtr{};
        }
        ShaderPtr SampleShaderOf()
        {
            const auto vs = CompileGpuFunction(*device, kGpuSampleSource, ShaderStageFlagBit::VS, "VSMain");
            const auto fs = CompileGpuFunction(*device, kGpuSampleSource, ShaderStageFlagBit::FS, "PSMain");
            if (!vs || !fs)
                return {};
            Shader::Descriptor descriptor{};
            descriptor.vs = vs.Get();
            descriptor.ps = fs.Get();
            return ShaderPtr(device->CreateShader(descriptor));
        }
        BufferPtr Readback(FrameGraphBuilder &builder, GraphImageHandle image)
        {
            auto       buffer = BufferOf(false);
            const auto target = std::get<GraphBufferHandle>(builder.Import(buffer, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
            BufferImageCopy region{};
            region.subRange.layers = 1;
            region.imageExtent     = {8, 8, 1};
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(
                builder.Copy(BufferImageCopyPass{target, image, region, ImageCopyDirection::IMAGE_TO_BUFFER})));
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{target, 0, 256})));
            return buffer;
        }
        std::pair<std::shared_ptr<const FrozenFrameGraph>, BufferPtr> Graph(bool fragmented = true)
        {
            FrameGraphBuilder builder;
            const auto        image = std::get<GraphImageHandle>(builder.Import(ImageOf()));
            const auto        red = ShaderOf(), green = ShaderOf(true);
            FrameRasterPass   pass;
            pass.color           = image;
            const uint32_t count = fragmented ? 65 : 1;
            for (uint32_t i = 0; i < count; ++i)
                pass.draws.push_back({i + 1 == count ? green : red, {}, {3, 1, 0, i}, {}});
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(pass))));
            if (fragmented) {
                for (uint32_t i = 65; i < 70; ++i) {
                    FrameRasterPass next;
                    next.color = image;
                    next.load  = LoadOp::LOAD;
                    next.draws.push_back({i == 69 ? red : green, {}, {3, 1, 0, i}, {{4, 0}, {4, 8}}});
                    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(next))));
                }
            }
            auto buffer = Readback(builder, image);
            return {std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()), std::move(buffer)};
        }
        DeviceFrameLease Begin()
        {
            auto result = context->TryBeginSlot();
            EXPECT_TRUE(std::holds_alternative<DeviceFrameLease>(result));
            return std::holds_alternative<DeviceFrameLease>(result) ? std::get<DeviceFrameLease>(result) : DeviceFrameLease{};
        }
        EncodingTicket Dispatch(std::shared_ptr<const FrozenFrameGraph> graph)
        {
            auto compiled = context->Compile(Begin(), std::move(graph));
            EXPECT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
            if (!std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled))
                return {};
            auto plan   = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
            auto result = context->Dispatch(plan);
            EXPECT_FALSE(plan);
            EXPECT_TRUE(std::holds_alternative<EncodingTicket>(result));
            return std::holds_alternative<EncodingTicket>(result) ? std::get<EncodingTicket>(result) : EncodingTicket{};
        }
        FrameCollectResult Collect(const EncodingTicket &ticket)
        {
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            auto       result   = context->TryCollect(ticket);
            while (std::holds_alternative<FramePending>(result) && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(1ms);
                result = context->TryCollect(ticket);
            }
            return result;
        }
        void Complete(size_t count = 1)
        {
            const auto deadline  = std::chrono::steady_clock::now() + 5s;
            size_t     completed = 0;
            while (completed < count && std::chrono::steady_clock::now() < deadline) {
                std::array<FrameCompletion, 2> output;
                const auto                     received = context->PollCompleted(output);
                for (size_t i = 0; i < received; ++i)
                    EXPECT_EQ(output[i].status, FrameCompletionStatus::COMPLETE);
                completed += received;
                if (!received)
                    std::this_thread::sleep_for(1ms);
            }
            EXPECT_EQ(completed, count);
        }
        void Execute(std::shared_ptr<const FrozenFrameGraph> graph, const std::function<void(const D3D12CompiledFrame &)> &inspect = {})
        {
            auto compiled = context->Compile(Begin(), std::move(graph));
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
            auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
            if (inspect)
                inspect(*static_cast<const D3D12CompiledFrame *>(plan.get()));
            auto dispatched = context->Dispatch(plan);
            ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
            auto result = Collect(std::get<EncodingTicket>(dispatched));
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(result));
            auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(result));
            ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
            Complete();
        }
        D3D12Device                        *device = nullptr;
        std::unique_ptr<DeviceFrameContext> context;
        ComPtr<ID3D12InfoQueue>             debug;
    };
} // namespace

TEST_F(D3D12FrameCompilerTest, FullscreenGeneratedTriangleReadsBackThroughOwnCompiler)
{
    FrameGraphBuilder builder;
    auto              image = std::get<GraphImageHandle>(builder.Import(ImageOf()));
    FrameRasterPass   pass;
    pass.color = image;
    pass.draws.push_back({ShaderOf(), {}, {3, 1, 0, 0}, {}});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Fullscreen(std::move(pass))));
    auto readback = Readback(builder, image);
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
    auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t i = 0; i < 64; ++i) {
        EXPECT_EQ(pixels[i * 4], 255);
        EXPECT_EQ(pixels[i * 4 + 1], 0);
        EXPECT_EQ(pixels[i * 4 + 2], 0);
        EXPECT_EQ(pixels[i * 4 + 3], 255);
    }
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, IndirectCommandSignaturesRemainAliveAfterCacheEviction)
{
    constexpr uint32_t                            signatureCount = 130;
    std::array<CmdDrawLinear, signatureCount + 1> commands;
    commands.fill({3, 1, 0, 5});
    Buffer::Descriptor descriptor;
    descriptor.size   = sizeof(commands);
    descriptor.usage  = BufferUsageFlagBit::INDIRECT;
    descriptor.memory = MemoryType::CPU_TO_GPU;
    auto arguments    = BufferPtr(device->CreateBuffer(descriptor));
    ASSERT_TRUE(arguments);
    auto *mapped = arguments->Map();
    ASSERT_TRUE(mapped);
    std::memcpy(mapped, commands.data(), sizeof(commands));
    arguments->UnMap();
    FrameGraphBuilder builder;
    const auto        image = std::get<GraphImageHandle>(builder.Import(ImageOf()));
    const auto        argumentHandle =
        std::get<GraphBufferHandle>(builder.Import(arguments, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true));
    const auto shader = ShaderOf();
    ASSERT_TRUE(shader);
    FrameRasterPass pass;
    pass.color = image;
    for (uint32_t i = 1; i <= signatureCount; ++i) {
        RasterDraw draw;
        draw.shader   = shader;
        draw.indirect = RasterIndirectDraw{{argumentHandle, 0, sizeof(commands)}, 2, i * static_cast<uint32_t>(sizeof(CmdDrawLinear))};
        pass.draws.push_back(std::move(draw));
    }
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(pass))));
    auto readback = Readback(builder, image);
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
    const auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t i = 0; i < 64; ++i) {
        EXPECT_EQ(pixels[i * 4], 255);
        EXPECT_EQ(pixels[i * 4 + 1], 0);
        EXPECT_EQ(pixels[i * 4 + 2], 0);
        EXPECT_EQ(pixels[i * 4 + 3], 255);
    }
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, InvalidDirectIndirectCommandRejectsSubmission)
{
    std::unique_ptr<CommandPool> pool(device->CreateCommandPool(QueueType::GRAPHICS));
    ASSERT_TRUE(pool);
    auto *command = pool->Allocate();
    ASSERT_TRUE(command);
    command->Begin();
    auto encoder = command->CreateComputeEncoder();
    ASSERT_TRUE(encoder);
    encoder->DispatchIndirect(nullptr, 0);
    encoder.reset();
    command->End();
    SubmitInfo info;
    info.commandBuffers.push_back(command);
    const auto result = device->GetQueue(QueueType::GRAPHICS)->TrySubmit(info);
    EXPECT_EQ(result.status, QueueSubmitStatus::REJECTED);
    EXPECT_EQ(result.error.nativeCode, E_INVALIDARG);
}

TEST_F(D3D12FrameCompilerTest, DirectAndIndirectComputeStorageBufferWritesReadBack)
{
    for (const bool indirect : {false, true}) {
        SCOPED_TRACE(indirect ? "indirect" : "direct");
        FrameGraphBuilder builder;
        auto              storage = StorageBufferOf();
        const auto        source =
            std::get<GraphBufferHandle>(builder.Import(FrameGraphBuffer{storage, 64, CopyBufferState::COMMON, CopyBufferState::COMMON, false}));
        auto       readback = BufferOf(false);
        const auto target   = std::get<GraphBufferHandle>(builder.Import(readback, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
        FrameComputePass    compute;
        ComputeBindingDraft computeBindings;
        compute.shader   = ComputeShaderOf();
        compute.dispatch = CmdDispatch{4, 1, 1};
        if (indirect) {
            const CmdDispatch  dispatch{4, 1, 1};
            Buffer::Descriptor argumentDesc;
            argumentDesc.size   = sizeof(dispatch);
            argumentDesc.usage  = BufferUsageFlagBit::TRANSFER_SRC;
            argumentDesc.memory = MemoryType::CPU_TO_GPU;
            const auto upload   = BufferPtr(device->CreateBuffer(argumentDesc));
            ASSERT_TRUE(upload);
            auto *arguments = upload->Map();
            ASSERT_TRUE(arguments);
            std::memcpy(arguments, &dispatch, sizeof(dispatch));
            upload->UnMap();
            argumentDesc.usage        = BufferUsageFlagBit::TRANSFER_DST | BufferUsageFlagBit::INDIRECT;
            argumentDesc.memory       = MemoryType::GPU_ONLY;
            const auto argumentBuffer = BufferPtr(device->CreateBuffer(argumentDesc));
            ASSERT_TRUE(argumentBuffer);
            const auto from = std::get<GraphBufferHandle>(builder.Import(upload, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true));
            const auto to   = std::get<GraphBufferHandle>(builder.Import(argumentBuffer, CopyBufferState::COMMON, CopyBufferState::COMMON, false));
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(BufferCopyPass{from, to, 0, 0, sizeof(dispatch)})));
            compute.dispatch = ComputeIndirectDispatch{{to, 0, sizeof(dispatch)}};
        }
        computeBindings.buffers.push_back({0, 0, {source, 0, 64}, 0, FrameAccessMode::WRITE});
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(compute, std::move(computeBindings))));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute(std::move(compute))));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(BufferCopyPass{source, target, 0, 0, 64})));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{target, 0, 64})));
        Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
        auto *values = static_cast<const uint32_t *>(static_cast<const void *>(readback->Map()));
        ASSERT_TRUE(values);
        for (uint32_t i = 0; i < 4; ++i)
            EXPECT_EQ(values[i], i + 7);
        readback->UnMap();
    }
}

TEST_F(D3D12FrameCompilerTest, ComputeStorageImageIsSampledByRaster)
{
    FrameGraphBuilder   builder;
    const auto          source = std::get<GraphImageHandle>(builder.Import(StorageImageOf()));
    const auto          output = std::get<GraphImageHandle>(builder.Import(ImageOf()));
    FrameComputePass    compute;
    ComputeBindingDraft computeBindings;
    compute.shader   = ComputeImageShaderOf();
    compute.dispatch = CmdDispatch{8, 8, 1};
    computeBindings.images.push_back({0, 0, source, {}, FrameAccessMode::WRITE});
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(compute, std::move(computeBindings))));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute(std::move(compute))));
    FrameRasterPass raster;
    raster.color = output;
    RasterDraw         draw;
    RasterBindingDraft drawBindings;
    draw.shader  = SampleShaderOf();
    draw.command = {3, 1, 0, 0};
    drawBindings.images.push_back({0, 0, source, {}});
    drawBindings.samplers.push_back({0, 1, SamplerPtr(device->CreateSampler({}))});
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(drawBindings))));
    raster.draws.push_back(std::move(draw));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(raster))));
    auto readback = Readback(builder, output);
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
    auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t i = 0; i < 64; ++i) {
        EXPECT_EQ(pixels[i * 4], 0);
        EXPECT_EQ(pixels[i * 4 + 1], 255);
        EXPECT_EQ(pixels[i * 4 + 2], 0);
        EXPECT_EQ(pixels[i * 4 + 3], 255);
    }
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, SharedImageCombinesVertexAndFragmentReadStates)
{
    constexpr const char *source = R"(
[AuroraResource(0,0,"fixture/stage-sample")] [[vk::binding(0,0)]] Texture2D<float4> vertexImage : register(t0);
[AuroraResource(0,1,"fixture/stage-sample")] [[vk::binding(1,0)]] Texture2D<float4> fragmentImage : register(t1);
struct Varying { float4 position : SV_Position; float4 value : COLOR; };
Varying VSMain(uint i : SV_VertexID) {
    float2 positions[3] = {float2(-1,-1), float2(-1,3), float2(3,-1)};
    Varying output;
    output.position = float4(positions[i], 0, 1);
    output.value = vertexImage.Load(int3(0,0,0));
    return output;
}
float4 PSMain(Varying input) : SV_Target { return (input.value + fragmentImage.Load(int3(0,0,0))) * 0.5; }
)";
    const auto            vs     = CompileGpuFunction(*device, source, ShaderStageFlagBit::VS, "VSMain");
    const auto            fs     = CompileGpuFunction(*device, source, ShaderStageFlagBit::FS, "PSMain");
    ASSERT_TRUE(vs);
    ASSERT_TRUE(fs);
    Shader::Descriptor descriptor{};
    descriptor.vs = vs.Get();
    descriptor.ps = fs.Get();
    auto shader   = ShaderPtr(device->CreateShader(descriptor));
    ASSERT_TRUE(shader);

    FrameGraphBuilder builder;
    auto              input = StorageImageOf();
    ASSERT_TRUE(input.image);
    const auto       native  = static_cast<D3D12Image *>(input.image.Get())->GetNativeHandle();
    const auto       sampled = std::get<GraphImageHandle>(builder.Import(std::move(input)));
    const auto       output  = std::get<GraphImageHandle>(builder.Import(ImageOf()));
    FrameComputePass compute;
    compute.shader   = ComputeImageShaderOf();
    compute.dispatch = CmdDispatch{8, 8, 1};
    ComputeBindingDraft computeBindings;
    computeBindings.images.push_back({0, 0, sampled, {}, FrameAccessMode::WRITE});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(compute, std::move(computeBindings))));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute(std::move(compute))));

    FrameRasterPass raster;
    raster.color = output;
    RasterDraw draw;
    draw.shader  = std::move(shader);
    draw.command = {3, 1, 0, 0};
    RasterBindingDraft bindings;
    bindings.images.push_back({0, 0, sampled, {}});
    bindings.images.push_back({0, 1, sampled, {}});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
    raster.draws.push_back(std::move(draw));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(raster))));
    auto readback = Readback(builder, output);
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()), [&](const D3D12CompiledFrame &plan) {
        uint32_t transitions = 0;
        for (const auto &task : plan.encoder->tasks) {
            if (!std::holds_alternative<D3D12RasterFragment>(task.operation))
                continue;
            for (const auto &barrier : task.before) {
                if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || barrier.Transition.pResource != native)
                    continue;
                ++transitions;
                EXPECT_EQ(barrier.Transition.Subresource, 0u);
                EXPECT_EQ(barrier.Transition.StateBefore, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                EXPECT_EQ(barrier.Transition.StateAfter, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
        EXPECT_EQ(transitions, 1u);
    });
    const auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t i = 0; i < 64; ++i) {
        EXPECT_EQ(pixels[i * 4], 0);
        EXPECT_EQ(pixels[i * 4 + 1], 255);
        EXPECT_EQ(pixels[i * 4 + 2], 0);
        EXPECT_EQ(pixels[i * 4 + 3], 255);
    }
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, ComputePipelineCacheReusesAcrossCompilesAndRetainsEvictedPlans)
{
    const auto function = CompileGpuFunction(*device, kGpuComputeUniformSource, ShaderStageFlagBit::CS, "CSMain");
    ASSERT_TRUE(function);
    Shader::Descriptor descriptor{};
    descriptor.cs              = function.Get();
    descriptor.bindingPolicies = ComputeUniformPolicies(false);
    auto shader                = ShaderPtr(device->CreateShader(descriptor));
    ASSERT_TRUE(shader);
    auto [graph, readback] = RepeatedComputeUniformGraph(*device, shader, false, false);
    ASSERT_TRUE(graph);
    ASSERT_TRUE(readback);
    DxProbe                          probe(*device);
    CounterPtr<D3D12ComputePipeline> first;
    for (uint32_t iteration = 0; iteration < 3; ++iteration) {
        Execute(graph, [&](const D3D12CompiledFrame &plan) {
            uint32_t dispatches = 0;
            for (const auto &task : plan.encoder->tasks) {
                const auto *step = std::get_if<D3D12ComputeStep>(&task.operation);
                if (!step)
                    continue;
                ++dispatches;
                if (!first && iteration == 0)
                    first = step->pipeline;
                if (iteration < 2)
                    EXPECT_EQ(step->pipeline.Get(), first.Get());
            }
            EXPECT_EQ(dispatches, 2u);
            EXPECT_EQ(probe.computePipelines, iteration < 2 ? 1u : 2u);
            if (iteration == 1) {
                first.Reset(nullptr);
                device->GetFrameComputePipelineCache().Clear();
            }
        });
        const auto *values = static_cast<const uint32_t *>(static_cast<const void *>(readback->Map()));
        ASSERT_TRUE(values);
        for (uint32_t i = 0; i < 4; ++i)
            EXPECT_EQ(values[i], 81u + i);
        readback->UnMap();
    }
}

TEST_F(D3D12FrameCompilerTest, GpuProducedStorageCombinesVertexAndShaderReadSynchronization)
{
    for (const bool computeProducer : {false, true}) {
        auto [graph, readback] = RasterStorageGraph(*device, computeProducer);
        ASSERT_TRUE(graph);
        ASSERT_TRUE(readback);
        Execute(graph, [&](const D3D12CompiledFrame &plan) {
            uint32_t combined = 0;
            for (const auto &task : plan.encoder->tasks) {
                if (!std::holds_alternative<D3D12RasterFragment>(task.operation))
                    continue;
                const auto state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                for (const auto &barrier : task.before)
                    if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION && barrier.Transition.StateAfter == state) {
                        ++combined;
                        EXPECT_EQ(barrier.Transition.StateBefore,
                                  computeProducer ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COPY_DEST);
                    }
            }
            EXPECT_EQ(combined, 1u);
        });
        const auto *pixels = readback->Map();
        ASSERT_TRUE(pixels);
        for (uint32_t i = 0; i < 64; ++i) {
            EXPECT_EQ(pixels[i * 4], 0);
            EXPECT_EQ(pixels[i * 4 + 1], 255);
            EXPECT_EQ(pixels[i * 4 + 2], 0);
            EXPECT_EQ(pixels[i * 4 + 3], 255);
        }
        readback->UnMap();
    }
}

TEST_F(D3D12FrameCompilerTest, BindingGroupsReuseTablesWhileDynamicOffsetsAndBaseRangesStayIndependent)
{
    const auto function = CompileGpuFunction(*device, kGpuComputeUniformSource, ShaderStageFlagBit::CS, "CSMain");
    ASSERT_TRUE(function);
    for (uint32_t scenario = 0; scenario < 3; ++scenario) {
        const bool         dynamic      = scenario == 1;
        const bool         changedRange = scenario == 2;
        Shader::Descriptor descriptor{};
        descriptor.cs              = function.Get();
        descriptor.bindingPolicies = ComputeUniformPolicies(dynamic);
        auto shader                = ShaderPtr(device->CreateShader(descriptor));
        ASSERT_TRUE(shader);
        auto [graph, readback] = RepeatedComputeUniformGraph(*device, std::move(shader), dynamic, changedRange);
        ASSERT_TRUE(graph);
        ASSERT_TRUE(readback);
        Execute(graph, [&](const D3D12CompiledFrame &plan) {
            std::vector<const D3D12ComputeStep *> steps;
            for (const auto &task : plan.encoder->tasks)
                if (const auto *compute = std::get_if<D3D12ComputeStep>(&task.operation))
                    steps.push_back(compute);
            ASSERT_EQ(steps.size(), 2u);
            ASSERT_EQ(steps[0]->tables.size(), dynamic ? 1u : 2u);
            ASSERT_EQ(steps[1]->tables.size(), steps[0]->tables.size());
            EXPECT_EQ(steps[0]->tables.back().descriptor.ptr, steps[1]->tables.back().descriptor.ptr);
            if (changedRange)
                EXPECT_NE(steps[0]->tables.front().descriptor.ptr, steps[1]->tables.front().descriptor.ptr);
            else
                EXPECT_EQ(steps[0]->tables.front().descriptor.ptr, steps[1]->tables.front().descriptor.ptr);
            if (dynamic) {
                ASSERT_EQ(steps[0]->uniforms.size(), 2u);
                ASSERT_EQ(steps[1]->uniforms.size(), 2u);
                for (uint32_t i = 0; i < 2; ++i) {
                    EXPECT_EQ(steps[0]->uniforms[i].root, steps[1]->uniforms[i].root);
                    EXPECT_NE(steps[0]->uniforms[i].address, steps[1]->uniforms[i].address);
                }
            }
        });
        const auto *values = static_cast<const uint32_t *>(static_cast<const void *>(readback->Map()));
        ASSERT_TRUE(values);
        for (uint32_t i = 0; i < 4; ++i)
            EXPECT_EQ(values[i], (dynamic || changedRange ? 117u : 81u) + i);
        readback->UnMap();
    }
}

TEST_F(D3D12FrameCompilerTest, CustomReadsStorageImageAndBuffer)
{
    const auto function = CompileGpuFunction(*device, kGpuStorageReadSource, ShaderStageFlagBit::CS, "CSMain");
    ASSERT_TRUE(function);
    Shader::Descriptor desc{};
    desc.cs           = function.Get();
    const auto shader = ShaderPtr(device->CreateShader(desc));
    ASSERT_TRUE(shader);
    auto [graph, readback] = CustomStorageReadGraph(*device, ComputeImageShaderOf(), ComputeShaderOf(), shader);
    ASSERT_TRUE(graph);
    Execute(graph);
    const auto *values = reinterpret_cast<const uint32_t *>(readback->Map());
    ASSERT_TRUE(values);
    for (uint32_t i = 0; i < 4; ++i)
        EXPECT_EQ(values[i], 262u + i);
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, CustomComputeWritesDeclaredBufferReadBack)
{
    auto                        shader = ComputeShaderOf();
    ComputePipeline::Descriptor pipelineDesc{};
    pipelineDesc.cs = shader.Get();
    CounterPtr<ComputePipeline> pipeline(device->CreatePipelineState(pipelineDesc));
    ASSERT_TRUE(pipeline);
    ResourceGroup::Descriptor groupDesc{shader.Get(), 0};
    CounterPtr<ResourceGroup> group(device->CreateResourceGroup(groupDesc));
    ASSERT_TRUE(group);
    auto descriptor = group->CreateEncoder();
    ASSERT_TRUE(descriptor);

    FrameGraphBuilder builder;
    auto              storage = StorageBufferOf();
    const auto        declared =
        std::get<GraphBufferHandle>(builder.Import(FrameGraphBuffer{storage, 64, CopyBufferState::COMMON, CopyBufferState::COMMON, false}));
    ASSERT_TRUE(descriptor->WriteBuffer(0, storage.Get(), 0, 64, 0));
    ASSERT_TRUE(descriptor->End());
    auto callback            = std::make_shared<D3D12CustomComputeEncoder>();
    callback->pipeline       = pipeline.Get();
    callback->group          = group.Get();
    auto            readback = BufferOf(false);
    const auto      target   = std::get<GraphBufferHandle>(builder.Import(readback, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
    FrameCustomPass custom{"custom compute"};
    custom.encoder = callback;
    custom.buffers.push_back({0, 0, {declared, 0, 64}, 0, FrameAccessMode::WRITE, FrameBufferBindingKind::STORAGE});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Custom(std::move(custom))));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(BufferCopyPass{declared, target, 0, 0, 64})));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{target, 0, 64})));
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
    auto *values = static_cast<const uint32_t *>(static_cast<const void *>(readback->Map()));
    ASSERT_TRUE(values);
    for (uint32_t i = 0; i < 4; ++i)
        EXPECT_EQ(values[i], i + 7);
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, ComputeGpuUniformsUseConstantStateAndValidRootParameters)
{
    const auto function = CompileGpuFunction(*device, kGpuComputeUniformSource, ShaderStageFlagBit::CS, "CSMain");
    ASSERT_TRUE(function);
    for (const bool dynamic : {false, true}) {
        Shader::Descriptor descriptor{};
        descriptor.cs              = function.Get();
        descriptor.bindingPolicies = ComputeUniformPolicies(dynamic);
        auto shader                = ShaderPtr(device->CreateShader(descriptor));
        ASSERT_TRUE(shader);
        auto [graph, readback] = ComputeUniformGraph(*device, std::move(shader), dynamic);
        ASSERT_TRUE(graph);
        Execute(std::move(graph), [&](const D3D12CompiledFrame &plan) {
            const auto &task    = plan.encoder->tasks[1];
            const auto *compute = std::get_if<D3D12ComputeStep>(&task.operation);
            ASSERT_TRUE(compute);
            EXPECT_EQ(compute->tables.size(), dynamic ? 1u : 2u);
            EXPECT_EQ(compute->uniforms.size(), dynamic ? 2u : 0u);
            for (const auto &table : compute->tables)
                EXPECT_NE(table.root, UINT32_MAX);
            EXPECT_TRUE(std::any_of(task.before.begin(), task.before.end(), [](const auto &barrier) {
                return barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION &&
                       barrier.Transition.StateAfter == D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
            }));
        });
        const auto *values = reinterpret_cast<const uint32_t *>(readback->Map());
        ASSERT_TRUE(values);
        for (uint32_t i = 0; i < 4; ++i)
            EXPECT_EQ(values[i], 81u + i);
        readback->UnMap();
    }
}

TEST_F(D3D12FrameCompilerTest, ConsecutiveComputeUavAccessesSynchronizeBuffersAndImages)
{
    FrameGraphBuilder builder;
    const auto storage = std::get<GraphBufferHandle>(builder.Import(StorageBufferOf(), CopyBufferState::COMMON, CopyBufferState::COMMON, false));
    const auto image   = std::get<GraphImageHandle>(builder.Import(StorageImageOf()));
    for (const bool accumulate : {false, true}) {
        FrameComputePass    pass;
        ComputeBindingDraft passBindings;
        pass.shader   = ComputeShaderOf(accumulate);
        pass.dispatch = CmdDispatch{4, 1, 1};
        passBindings.buffers.push_back({0, 0, {storage, 0, 16}, 0, accumulate ? FrameAccessMode::READ_WRITE : FrameAccessMode::WRITE});
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, std::move(passBindings))));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute(std::move(pass))));
        FrameComputePass    fill;
        ComputeBindingDraft fillBindings;
        fill.shader   = ComputeImageShaderOf();
        fill.dispatch = CmdDispatch{8, 8, 1};
        fillBindings.images.push_back({0, 0, image, {}, accumulate ? FrameAccessMode::READ_WRITE : FrameAccessMode::WRITE});
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(fill, std::move(fillBindings))));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute(std::move(fill))));
    }
    auto       readback = BufferOf(false);
    const auto target   = std::get<GraphBufferHandle>(builder.Import(readback, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({storage, target, 0, 0, 16})));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({target, 0, 16})));
    auto imageReadback = Readback(builder, image);
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()), [](const D3D12CompiledFrame &plan) {
        for (const auto index : {2u, 3u}) {
            const auto &barriers = plan.encoder->tasks[index].before;
            EXPECT_TRUE(std::any_of(barriers.begin(), barriers.end(),
                                    [](const auto &barrier) { return barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_UAV && barrier.UAV.pResource; }));
        }
    });
    const auto *values = reinterpret_cast<const uint32_t *>(readback->Map());
    ASSERT_TRUE(values);
    for (uint32_t i = 0; i < 4; ++i)
        EXPECT_EQ(values[i], 107u + i);
    readback->UnMap();
    const auto *pixels = imageReadback->Map();
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels[1], 255u);
    imageReadback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, ComputeRasterInterleavingIsStableAcrossWorkerCounts)
{
    struct Result {
        std::array<uint32_t, 4> values{};
        std::array<uint8_t, 4>  pixel{};
    };
    auto run = [&](uint32_t workers) {
        ResetContext(workers);
        FrameGraphBuilder builder;
        const auto        image = std::get<GraphImageHandle>(builder.Import(ImageOf()));
        FrameRasterPass   raster;
        raster.color = image;
        raster.draws.push_back({ShaderOf(), {}, {3, 1, 0, 0}, {}});
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(raster))));
        auto       storage = StorageBufferOf();
        const auto source =
            std::get<GraphBufferHandle>(builder.Import(FrameGraphBuffer{storage, 64, CopyBufferState::COMMON, CopyBufferState::COMMON, false}));
        FrameComputePass    compute;
        ComputeBindingDraft computeBindings;
        compute.shader   = ComputeShaderOf();
        compute.dispatch = CmdDispatch{4, 1, 1};
        computeBindings.buffers.push_back({0, 0, {source, 0, 64}, 0, FrameAccessMode::WRITE});
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(compute, std::move(computeBindings))));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute(std::move(compute))));
        auto       imageReadback = Readback(builder, image);
        auto       host          = BufferOf(false);
        const auto target        = std::get<GraphBufferHandle>(builder.Import(host, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(BufferCopyPass{source, target, 0, 0, 64})));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{target, 0, 64})));
        Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
        Result result;
        auto  *values = static_cast<const uint32_t *>(static_cast<const void *>(host->Map()));
        EXPECT_TRUE(values);
        if (values)
            std::copy_n(values, 4, result.values.begin());
        host->UnMap();
        auto *pixels = imageReadback->Map();
        EXPECT_TRUE(pixels);
        if (pixels)
            std::copy_n(pixels, 4, result.pixel.begin());
        imageReadback->UnMap();
        return result;
    };
    const auto serial   = run(1);
    const auto parallel = run(2);
    EXPECT_EQ(serial.values, parallel.values);
    EXPECT_EQ(serial.pixel, parallel.pixel);
    EXPECT_EQ(serial.values[0], 7u);
    EXPECT_EQ(serial.pixel[0], 255u);
    EXPECT_EQ(serial.pixel[1], 0u);
    EXPECT_EQ(serial.pixel[2], 0u);
}

TEST_F(D3D12FrameCompilerTest, SerialAndParallelProduceSameOrderedPixels)
{
    for (uint32_t workers : {1u, 2u}) {
        ResetContext(workers);
        for (uint32_t round = 0; round < 3; ++round) {
            auto [graph, buffer] = Graph();
            Execute(std::move(graph));
            auto *pixels = buffer->Map();
            ASSERT_TRUE(pixels);
            for (uint32_t y = 0; y < 8; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    const auto i = (y * 8 + x) * 4;
                    EXPECT_EQ(pixels[i], x < 4 ? 0 : 255);
                    EXPECT_EQ(pixels[i + 1], x < 4 ? 255 : 0);
                    EXPECT_EQ(pixels[i + 2], 0);
                    EXPECT_EQ(pixels[i + 3], 255);
                }
            buffer->UnMap();
        }
    }
}

TEST_F(D3D12FrameCompilerTest, TightRowsUploadReadbackAndIntermediateLoad)
{
    FrameGraphBuilder builder;
    const auto        image  = std::get<GraphImageHandle>(builder.Import(ImageOf()));
    auto              upload = BufferOf(true, 260);
    auto             *pixels = upload->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t i = 0; i < 256; ++i)
        pixels[i + 4] = static_cast<uint8_t>(i);
    upload->UnMap();
    const auto      source = std::get<GraphBufferHandle>(builder.Import(upload, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true));
    BufferImageCopy region{};
    region.bufferOffset    = 4;
    region.subRange.layers = 1;
    region.imageExtent     = {8, 8, 1};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
        builder.Copy(BufferImageCopyPass{source, image, region, ImageCopyDirection::BUFFER_TO_IMAGE})));
    auto            before = Readback(builder, image);
    FrameRasterPass pass;
    pass.color = image;
    pass.load  = LoadOp::LOAD;
    pass.draws.push_back({ShaderOf(), {}, {3, 1, 0, 0}, {{4, 0}, {4, 8}}});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(pass))));
    auto after = Readback(builder, image);
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
    pixels = before->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t i = 0; i < 256; ++i)
        EXPECT_EQ(pixels[i], static_cast<uint8_t>(i));
    before->UnMap();
    pixels = after->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint8_t red[4] = {255, 0, 0, 255};
        EXPECT_EQ(pixels[i], (i / 4) % 8 < 4 ? static_cast<uint8_t>(i) : red[i % 4]);
    }
    after->UnMap();
}

TEST_F(D3D12FrameCompilerTest, AlignedFourKUploadAndReadbackNeedNoScratch)
{
    DeviceFrameContextInitInfo info{1, 1, 101, 32};
    info.allocations.scratchBytes = 0;
    context.reset(device->CreateFrameContext(info));
    ASSERT_TRUE(context);
    Image::Descriptor descriptor;
    descriptor.extent       = {3840, 2160, 1};
    const auto       region = CopyRegion(3840, 2160, 0, 15360);
    const std::array uploads{CopyPatch{region, 17}};
    const std::array reads{region};
    CopyRoundTrip    result;
    BuildCopyRoundTrip(result, descriptor, uploads, reads);
    ASSERT_TRUE(result.graph);
    EXPECT_GT(result.expected.size(), 16u * 1024 * 1024);
    Execute(result.graph, [](const D3D12CompiledFrame &frame) {
        const auto copies = ImageCopies(frame);
        ASSERT_EQ(copies.size(), 2u);
        for (const auto *copy : copies) {
            EXPECT_TRUE(copy->direct);
            EXPECT_FALSE(copy->scratch);
            EXPECT_EQ(copy->footprint.Offset, 0u);
            EXPECT_EQ(copy->footprint.Footprint.RowPitch, 15360u);
        }
        EXPECT_TRUE(copies.front()->upload);
        EXPECT_FALSE(copies.back()->upload);
    });
    ExpectCopyBytes(result);
}

TEST_F(D3D12FrameCompilerTest, AlignedPaddedPartialSubresourcePreservesImageAndBufferGuards)
{
    DeviceFrameContextInitInfo info{1, 1, 101, 32};
    info.allocations.scratchBytes = 0;
    context.reset(device->CreateFrameContext(info));
    ASSERT_TRUE(context);
    Image::Descriptor descriptor;
    descriptor.extent      = {16, 12, 1};
    descriptor.mipLevels   = 2;
    descriptor.arrayLayers = 2;
    std::vector<CopyPatch>       uploads;
    std::vector<BufferImageCopy> reads;
    for (uint32_t layer = 0; layer < 2; ++layer)
        for (uint32_t level = 0; level < 2; ++level) {
            const uint32_t index = layer * 2 + level;
            uploads.push_back({CopyRegion(16 >> level, 12 >> level, 4096 + index * 4096, 256, level, layer), static_cast<uint8_t>(index * 29)});
            reads.push_back(CopyRegion(16 >> level, 12 >> level, 512 + index * 8192, 512, level, layer));
        }
    uploads.push_back({CopyRegion(3, 2, 512, 512, 1, 1, 2, 1), 193});
    reads.push_back(CopyRegion(3, 2, 32768, 768, 1, 1, 2, 1));
    CopyRoundTrip result;
    BuildCopyRoundTrip(result, descriptor, uploads, reads);
    ASSERT_TRUE(result.graph);
    Execute(result.graph, [](const D3D12CompiledFrame &frame) {
        const auto copies = ImageCopies(frame);
        ASSERT_EQ(copies.size(), 10u);
        uint32_t partialCopies = 0, readbackCopies = 0;
        for (const auto *copy : copies) {
            EXPECT_TRUE(copy->direct);
            EXPECT_FALSE(copy->scratch);
            EXPECT_EQ(copy->footprint.Offset, copy->bufferOffset);
            EXPECT_EQ(copy->footprint.Footprint.RowPitch, copy->bufferRowPitch);
            EXPECT_NE(copy->bufferOffset, 0u);
            if (!copy->upload) {
                ++readbackCopies;
                EXPECT_EQ(copy->bufferRowPitch, copy->imageBox.left ? 768u : 512u);
                EXPECT_EQ(copy->bufferOffset, copy->imageBox.left ? 32768u : 512u + copy->subresource * 8192u);
            }
            if (copy->imageBox.left) {
                ++partialCopies;
                EXPECT_EQ(copy->subresource, 3u);
                EXPECT_EQ(copy->imageBox.left, 2u);
                EXPECT_EQ(copy->imageBox.top, 1u);
                EXPECT_EQ(copy->imageBox.right, 5u);
                EXPECT_EQ(copy->imageBox.bottom, 3u);
            }
        }
        EXPECT_EQ(partialCopies, 2u);
        EXPECT_EQ(readbackCopies, 5u);
    });
    ExpectCopyBytes(result);
}

TEST_F(D3D12FrameCompilerTest, UnalignedUploadAndReadbackPreservePaddingAndGuards)
{
    DeviceFrameContextInitInfo info{1, 1, 101, 32};
    info.allocations.scratchBytes = 4096;
    context.reset(device->CreateFrameContext(info));
    ASSERT_TRUE(context);
    Image::Descriptor descriptor;
    descriptor.extent = {8, 8, 1};
    const std::array uploads{CopyPatch{CopyRegion(8, 8, 4, 36), 97}};
    const std::array reads{CopyRegion(8, 8, 12, 40)};
    CopyRoundTrip    result;
    BuildCopyRoundTrip(result, descriptor, uploads, reads);
    ASSERT_TRUE(result.graph);
    Execute(result.graph, [](const D3D12CompiledFrame &frame) {
        const auto copies = ImageCopies(frame);
        ASSERT_EQ(copies.size(), 2u);
        for (const auto *copy : copies) {
            EXPECT_FALSE(copy->direct);
            EXPECT_TRUE(copy->scratch);
            EXPECT_EQ(copy->footprint.Footprint.RowPitch, 256u);
            EXPECT_EQ(copy->rowBytes, 32u);
        }
        EXPECT_EQ(copies[0]->footprint.Offset, 0u);
        EXPECT_EQ(copies[1]->footprint.Offset, 2048u);
        EXPECT_EQ(copies[0]->bufferOffset, 4u);
        EXPECT_EQ(copies[1]->bufferOffset, 12u);
    });
    ExpectCopyBytes(result);
}

TEST_F(D3D12FrameCompilerTest, UnalignedScratchExhaustionRollsBackBeforeMixedCopyRecovery)
{
    DeviceFrameContextInitInfo info{1, 1, 101, 32};
    info.allocations.scratchBytes = 2048;
    context.reset(device->CreateFrameContext(info));
    ASSERT_TRUE(context);
    Image::Descriptor descriptor;
    descriptor.extent = {8, 8, 1};
    const std::array reads{CopyRegion(8, 8, 12, 40)};
    const std::array failingUploads{CopyPatch{CopyRegion(8, 8, 4, 36), 41}};
    CopyRoundTrip    failing;
    BuildCopyRoundTrip(failing, descriptor, failingUploads, reads);
    ASSERT_TRUE(failing.graph);
    DxProbe    probe(*device);
    const auto lease  = Begin();
    const auto failed = context->Compile(lease, failing.graph);
    ASSERT_TRUE(std::holds_alternative<FrameError>(failed));
    const auto &error = std::get<FrameError>(failed);
    EXPECT_EQ(error.code, FrameErrorCode::OUT_OF_MEMORY);
    EXPECT_EQ(error.message, "DX12 image copy scratch allocation failed (requested=1824, used=1824, budget=2048)");
    EXPECT_EQ(probe.createdLists, 0u);
    EXPECT_EQ(probe.submits, 0u);
    const std::array retryUploads{CopyPatch{CopyRegion(8, 8, 512, 256), 41}};
    CopyRoundTrip    retry;
    BuildCopyRoundTrip(retry, descriptor, retryUploads, reads);
    ASSERT_TRUE(retry.graph);
    auto compiled = context->Compile(lease, retry.graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto       plan   = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    const auto copies = ImageCopies(*static_cast<const D3D12CompiledFrame *>(plan.get()));
    ASSERT_EQ(copies.size(), 2u);
    EXPECT_TRUE(copies[0]->direct);
    EXPECT_FALSE(copies[0]->scratch);
    EXPECT_FALSE(copies[1]->direct);
    ASSERT_TRUE(copies[1]->scratch);
    EXPECT_EQ(copies[1]->footprint.Offset, 0u);
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = Collect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    Complete();
    EXPECT_EQ(probe.submits, 1u);
    ExpectCopyBytes(retry);
}

TEST_F(D3D12FrameCompilerTest, OversizedSingleRowPitchRejectsWithoutChangingReadbackAndLeaseRecovers)
{
    DeviceFrameContextInitInfo info{1, 1, 101, 32};
    info.allocations.scratchBytes = 0;
    context.reset(device->CreateFrameContext(info));
    ASSERT_TRUE(context);
    Image::Descriptor descriptor;
    descriptor.extent       = {8, 1, 1};
    const auto       region = CopyRegion(8, 1, 0, 256);
    const std::array uploads{CopyPatch{region, 73}};
    const std::array reads{region};
    CopyRoundTrip    original;
    BuildCopyRoundTrip(original, descriptor, uploads, reads);
    ASSERT_TRUE(original.graph);
    Execute(original.graph);
    ExpectCopyBytes(original);
    DxProbe    probe(*device);
    const auto lease = Begin();
    for (const auto direction : {ImageCopyDirection::BUFFER_TO_IMAGE, ImageCopyDirection::IMAGE_TO_BUFFER}) {
        SCOPED_TRACE(static_cast<uint32_t>(direction));
        FrameGraphBuilder builder;
        auto              image = ImageOf();
        image.initial           = ImageLayout::TRANSFER_SRC;
        image.initialized       = true;
        const auto imageHandle  = std::get<GraphImageHandle>(builder.Import(image));
        const auto source       = BufferOf(true, 32);
        ASSERT_TRUE(source);
        const auto buffer             = direction == ImageCopyDirection::BUFFER_TO_IMAGE ? source : original.readback;
        const auto state              = direction == ImageCopyDirection::BUFFER_TO_IMAGE ? CopyBufferState::HOST_WRITE : CopyBufferState::HOST_READ;
        const auto bufferHandle       = std::get<GraphBufferHandle>(builder.Import(buffer, state, state, true));
        auto       invalidRegion      = region;
        invalidRegion.bufferRowLength = 1u << 30;
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
            builder.Copy(BufferImageCopyPass{bufferHandle, imageHandle, invalidRegion, direction, true})));
        auto frozen = builder.Freeze();
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
        const auto rejected = context->Compile(lease, std::get<std::shared_ptr<const FrozenFrameGraph>>(std::move(frozen)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(rejected));
        EXPECT_EQ(std::get<FrameError>(rejected).code, FrameErrorCode::COMPILE_FAILED);
        EXPECT_TRUE(
            std::get<FrameError>(rejected).message.starts_with("pass=0: Image copy row pitch exceeds the supported byte range image=0 graph="));
        EXPECT_EQ(probe.createdLists, 0u);
        EXPECT_EQ(probe.submits, 0u);
        ExpectCopyBytes(original);
    }
    CopyRoundTrip retry;
    BuildCopyRoundTrip(retry, descriptor, uploads, reads);
    ASSERT_TRUE(retry.graph);
    auto compiled = context->Compile(lease, retry.graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto       plan   = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    const auto copies = ImageCopies(*static_cast<const D3D12CompiledFrame *>(plan.get()));
    ASSERT_EQ(copies.size(), 2u);
    for (const auto *copy : copies) {
        EXPECT_TRUE(copy->direct);
        EXPECT_FALSE(copy->scratch);
        EXPECT_EQ(copy->footprint.Footprint.RowPitch, 256u);
    }
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = Collect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    Complete();
    EXPECT_EQ(probe.submits, 1u);
    ExpectCopyBytes(original);
    ExpectCopyBytes(retry);
}

TEST_F(D3D12FrameCompilerTest, ActualWorkersOverlapAndListsSubmitInPlanOrder)
{
    DxProbe probe(*device);
    probe.gateBegins = true;
    probe.delayFirst = true;
    Finally release{[&] {
        probe.Release();
        context.reset();
    }};
    auto [graph, buffer] = Graph();
    Execute(std::move(graph));
    EXPECT_GE(probe.maximum, 2u);
    EXPECT_EQ(probe.threads.size(), 2u);
    EXPECT_FALSE(probe.threads.contains(probe.coordinator));
    EXPECT_NE(probe.finishOrder.front(), 0u);
    EXPECT_EQ(probe.order, (std::vector<uint32_t>{0, 32, 64, 68}));
    EXPECT_LE(probe.allocators.size(), 2u);
    EXPECT_EQ(probe.submits, 1u);
}

TEST_F(D3D12FrameCompilerTest, LeaseBudgetsRollbackFailedCompilationAndReuseOnlyAfterRetirement)
{
    DeviceFrameContextInitInfo info{1, 2, 101, 32};
    info.allocations.renderTargets = 1;
    info.allocations.scratchBytes  = 2048;
    context.reset(device->CreateFrameContext(info));
    ASSERT_TRUE(context);
    DxProbe probe(*device);
    auto    lease = Begin();
    EXPECT_EQ(std::get<FrameError>(context->Compile(lease, Graph().first)).code, FrameErrorCode::OUT_OF_MEMORY);
    FrameGraphBuilder builder;
    auto              image = std::get<GraphImageHandle>(builder.Import(ImageOf()));
    FrameRasterPass   pass;
    pass.color = image;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(pass))));
    auto firstReadback  = Readback(builder, image);
    auto secondReadback = Readback(builder, image);
    auto twoCopies      = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    EXPECT_EQ(std::get<FrameError>(context->Compile(lease, twoCopies)).code, FrameErrorCode::OUT_OF_MEMORY);
    EXPECT_EQ(probe.createdLists, 0u);
    EXPECT_EQ(probe.submits, 0u);
    ID3D12DescriptorHeap *previousHeap    = nullptr;
    Buffer               *previousScratch = nullptr;
    for (uint32_t round = 0; round < 2; ++round) {
        auto [graph, buffer] = Graph(false);
        auto compiled        = context->Compile(lease, std::move(graph));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto        plan    = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        const auto &encoder = *static_cast<D3D12CompiledFrame *>(plan.get())->encoder;
        const auto &copy    = std::get<D3D12ImageCopyStep>(encoder.tasks.back().operation);
        EXPECT_EQ(copy.footprint.Offset, 0u);
        if (round) {
            EXPECT_EQ(encoder.renderTargets.Get(), previousHeap);
            EXPECT_EQ(copy.scratch.Get(), previousScratch);
        }
        previousHeap    = encoder.renderTargets.Get();
        previousScratch = copy.scratch.Get();
        auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        auto collected = Collect(std::get<EncodingTicket>(dispatched));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
        EXPECT_TRUE(std::holds_alternative<FrameBusy>(context->TryBeginSlot()));
        Complete();
        const auto *pixels = buffer->Map();
        ASSERT_TRUE(pixels);
        for (uint32_t i = 0; i < 64; ++i) {
            EXPECT_EQ(pixels[i * 4], 0u);
            EXPECT_EQ(pixels[i * 4 + 1], 255u);
        }
        buffer->UnMap();
        lease = Begin();
    }
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
}

TEST_F(D3D12FrameCompilerTest, TwoInflightSlotsKeepTheirAllocatorsAndResources)
{
    DxProbe             probe(*device);
    ComPtr<ID3D12Fence> gate;
    ASSERT_TRUE(SUCCEEDED(device->GetNativeHandle()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))));
    auto *queue = static_cast<D3D12Queue *>(device->GetQueue(QueueType::GRAPHICS))->GetNativeHandle();
    ASSERT_TRUE(SUCCEEDED(queue->Wait(gate.Get(), 1)));
    Finally                                  release{[&] {
        gate->Signal(1);
        context.reset();
    }};
    std::array<std::weak_ptr<const void>, 2> weak;
    for (uint32_t i = 0; i < 2; ++i) {
        auto [graph, buffer] = Graph();
        weak[i]              = TrackGraphGpuPayload(graph);
        auto collected       = Collect(Dispatch(std::move(graph)));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
        for (const auto &[allocator, owner] : probe.allocators)
            probe.protectedAllocators.insert(allocator);
    }
    EXPECT_TRUE(std::holds_alternative<FrameBusy>(context->TryBeginSlot()));
    for (const auto &entry : weak)
        EXPECT_FALSE(entry.expired());
    ASSERT_TRUE(SUCCEEDED(gate->Signal(1)));
    Complete(2);
    for (const auto &entry : weak)
        EXPECT_TRUE(entry.expired());
    probe.protectedAllocators.clear();
    auto [graph, buffer] = Graph();
    Execute(std::move(graph));
    EXPECT_GT(probe.resets, 0u);
}

TEST_F(D3D12FrameCompilerTest, CoarseBatchingAdaptsToTightRecordingBudgetAndLargeDrawScenes)
{
    // Tight budget (2 command lists) coalesces the fragmented graph instead of failing with OOM.
    {
        ResetContext(2, 1, 2);
        DxProbe probe(*device);
        auto [graph, buffer] = Graph();
        Execute(std::move(graph), [](const D3D12CompiledFrame &plan) {
            EXPECT_LE(plan.encoder->batches.size(), 2u);
        });
        EXPECT_LE(probe.begun, 2u);
        EXPECT_LE(probe.allocators.size(), 2u);
        EXPECT_EQ(probe.submits, 1u);
        const auto *pixels = buffer->Map();
        ASSERT_TRUE(pixels);
        EXPECT_EQ(pixels[0], 0u);
        EXPECT_EQ(pixels[1], 255u);
        EXPECT_EQ(pixels[4 * 4], 255u);
        EXPECT_EQ(pixels[4 * 4 + 1], 0u);
        buffer->UnMap();
    }
    // Budget=1 falls back to a single inline command list on the coordinator thread.
    {
        ResetContext(2, 1, 1);
        DxProbe probe(*device);
        auto [graph, buffer] = Graph();
        Execute(std::move(graph), [](const D3D12CompiledFrame &plan) {
            EXPECT_EQ(plan.encoder->batches.size(), 1u);
        });
        EXPECT_EQ(probe.begun, 1u);
        EXPECT_EQ(probe.threads.size(), 1u);
        EXPECT_TRUE(probe.threads.contains(probe.coordinator));
    }
    // Large draw scene exceeding old fixed 32-draw chunk cap scales cleanly within budget=4 and 1 allocator/worker.
    {
        ResetContext(2, 1, 4);
        DxProbe           probe(*device);
        FrameGraphBuilder builder;
        const auto        image = std::get<GraphImageHandle>(builder.Import(ImageOf()));
        const auto        red = ShaderOf(), green = ShaderOf(true);
        FrameRasterPass   heavy;
        heavy.color = image;
        for (uint32_t i = 0; i < 320; ++i)
            heavy.draws.push_back({i == 319 ? green : red, {}, {3, 1, 0, i}, {}});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(heavy))));
        for (uint32_t i = 0; i < 10; ++i) {
            FrameRasterPass tiny;
            tiny.color = image;
            tiny.load  = LoadOp::LOAD;
            tiny.draws.push_back({i == 9 ? red : green, {}, {3, 1, 0, 320 + i}, {{4, 0}, {4, 8}}});
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(tiny))));
        }
        auto readback = Readback(builder, image);
        Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()), [](const D3D12CompiledFrame &plan) {
            EXPECT_LE(plan.encoder->batches.size(), 4u);
            EXPECT_GE(plan.encoder->batches.size(), 2u);
        });
        EXPECT_LE(probe.begun, 4u);
        EXPECT_LE(probe.allocators.size(), 2u);
        const auto *pixels = readback->Map();
        ASSERT_TRUE(pixels);
        EXPECT_EQ(pixels[0], 0u);
        EXPECT_EQ(pixels[1], 255u);
        EXPECT_EQ(pixels[4 * 4], 255u);
        EXPECT_EQ(pixels[4 * 4 + 1], 0u);
        readback->UnMap();
    }
}

TEST_F(D3D12FrameCompilerTest, NativeEncodingFaultsDrainAndRetryIncludingPoisonedLists)
{
    for (auto fault :
         {DxProbe::Fault::ALLOCATOR, DxProbe::Fault::LIST, DxProbe::Fault::RESET_ALLOCATOR, DxProbe::Fault::BEGIN, DxProbe::Fault::END}) {
        SCOPED_TRACE(static_cast<int>(fault));
        ResetContext(2, 1);
        if (fault == DxProbe::Fault::RESET_ALLOCATOR) {
            auto [g, b] = Graph();
            Execute(std::move(g));
        }
        DxProbe probe(*device);
        probe.fault = fault;
        Finally cleanup{[&] { context.reset(); }};
        auto [graph, buffer]                               = Graph();
        const std::weak_ptr<const FrozenFrameGraph> weak   = graph;
        const auto                                  ticket = Dispatch(std::move(graph));
        auto                                        result = Collect(ticket);
        ASSERT_TRUE(std::holds_alternative<EncodingFailed>(result));
        EXPECT_EQ(std::get<EncodingFailed>(result).error.cause.nativeCode, E_OUTOFMEMORY);
        EXPECT_EQ(probe.concurrent, 0u);
        EXPECT_EQ(probe.submits, 0u);
        EXPECT_TRUE(weak.expired());
        EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryCollect(ticket)));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(ticket.frame.lease)));
        probe.fault          = DxProbe::Fault::NONE;
        auto [retry, output] = Graph();
        Execute(std::move(retry));
        EXPECT_EQ(probe.submits, 1u);
    }
}

TEST_F(D3D12FrameCompilerTest, DeviceLossDominatesEarlierOomAndCancellation)
{
    ResetContext(2, 1);
    DxProbe probe(*device);
    probe.gateBegins  = true;
    probe.holdEnd     = true;
    probe.endFailures = {{0, E_OUTOFMEMORY}, {32, DXGI_ERROR_DEVICE_REMOVED}};
    Finally release{[&] {
        probe.Release();
        context.reset();
    }};
    auto [graph, buffer]                               = Graph();
    const std::weak_ptr<const FrozenFrameGraph> weak   = graph;
    const auto                                  ticket = Dispatch(std::move(graph));
    {
        std::unique_lock lock(probe.mutex);
        ASSERT_TRUE(probe.cv.wait_for(lock, 5s, [&] { return probe.held && probe.finished; }));
    }
    EXPECT_TRUE(std::holds_alternative<FramePending>(context->TryCollect(ticket)));
    EXPECT_FALSE(weak.expired());
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->Cancel(ticket)));
    probe.Release();
    auto result = Collect(ticket);
    ASSERT_TRUE(std::holds_alternative<EncodingFailed>(result));
    EXPECT_EQ(std::get<EncodingFailed>(result).error.cause.code, GpuErrorCode::DEVICE_LOST);
    EXPECT_EQ(std::get<EncodingFailed>(result).error.cause.nativeCode, DXGI_ERROR_DEVICE_REMOVED);
    EXPECT_TRUE(weak.expired());
    EXPECT_EQ(probe.submits, 0u);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(ticket.frame.lease)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryBeginSlot()));
}

TEST_F(D3D12FrameCompilerTest, WrongTicketsAndLateCancellationDoNotConsumeAnotherSession)
{
    ResetContext(2, 1);
    DxProbe probe(*device);
    probe.gateBegins = true;
    probe.holdEnd    = true;
    Finally release{[&] {
        probe.Release();
        context.reset();
    }};
    auto [graph, buffer] = Graph();
    const auto ticket    = Dispatch(std::move(graph));
    for (uint32_t field = 0; field < 8; ++field) {
        auto wrong = ticket;
        if (field == 0)
            wrong.frame.lease.context.backend = API::VULKAN;
        if (field == 1)
            ++wrong.frame.lease.context.deviceEpoch;
        if (field == 2)
            ++wrong.frame.lease.context.contextId;
        if (field == 3)
            ++wrong.frame.lease.slot;
        if (field == 4)
            ++wrong.frame.lease.generation;
        if (field == 5)
            ++wrong.frame.graphId;
        if (field == 6)
            ++wrong.frame.planId;
        if (field == 7)
            ++wrong.sessionId;
        EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryCollect(wrong)));
        EXPECT_TRUE(std::holds_alternative<FrameError>(context->Cancel(wrong)));
    }
    probe.Release();
    {
        std::unique_lock lock(probe.mutex);
        ASSERT_TRUE(probe.cv.wait_for(lock, 5s, [&] { return probe.finished == 4; }));
    }
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->Cancel(ticket)));
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->Cancel(ticket)));
    EXPECT_TRUE(std::holds_alternative<EncodingCancelled>(Collect(ticket)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryCollect(ticket)));
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(ticket.frame.lease)));
    auto [next, output]   = Graph();
    const auto nextTicket = Dispatch(std::move(next));
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->Cancel(ticket)));
    auto result = Collect(nextTicket);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(result));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(result));
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->Cancel(nextTicket)));
    EXPECT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    EXPECT_TRUE(std::holds_alternative<SubmissionRejected>(context->Submit(recorded)));
    Complete();
}

TEST_F(D3D12FrameCompilerTest, UncertainSubmissionAndQueryFailureQuarantineUntilTeardown)
{
    for (bool uncertain : {false, true}) {
        ResetContext(2, 1);
        DxProbe probe(*device);
        Finally cleanup{[&] {
            probe.queryOverride = false;
            context.reset();
        }};
        auto [graph, buffer]                      = Graph();
        const std::weak_ptr<const void> weak      = TrackGraphGpuPayload(graph);
        const auto                      ticket    = Dispatch(std::move(graph));
        auto                            collected = Collect(ticket);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded    = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        probe.failSignal = uncertain;
        auto submitted   = context->Submit(recorded);
        ASSERT_EQ(std::holds_alternative<SubmissionIndeterminate>(submitted), uncertain);
        ASSERT_EQ(std::holds_alternative<SubmissionAccepted>(submitted), !uncertain);
        EXPECT_FALSE(recorded);
        EXPECT_EQ(probe.submits, 1u);
        probe.queryOverride = true;
        probe.queryValue    = 0;
        std::array<FrameCompletion, 1> output;
        EXPECT_EQ(context->PollCompleted(output), 0u);
        EXPECT_FALSE(weak.expired());
        probe.queryValue = UINT64_MAX;
        ASSERT_EQ(context->PollCompleted(output), 1u);
        EXPECT_EQ(output[0].status, FrameCompletionStatus::DEVICE_LOST);
        EXPECT_EQ(context->PollCompleted(output), 0u);
        EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryBeginSlot()));
        EXPECT_FALSE(weak.expired());
        probe.queryOverride = false;
        context.reset();
        EXPECT_TRUE(weak.expired());
    }
}

TEST_F(D3D12FrameCompilerTest, TeardownDrainsWorkersBeforeReleasingNativeStorage)
{
    DxProbe probe(*device);
    probe.gateBegins = true;
    probe.holdEnd    = true;
    probe.holdIdle   = true;
    std::future<void> teardown;
    Finally           release{[&] {
        probe.Release();
        {
            std::lock_guard lock(probe.mutex);
            probe.releaseIdle = true;
            probe.cv.notify_all();
        }
        if (teardown.valid())
            teardown.wait();
        context.reset();
    }};
    auto [graph, buffer]                             = Graph();
    const std::weak_ptr<const FrozenFrameGraph> weak = graph;
    Dispatch(std::move(graph));
    {
        std::unique_lock lock(probe.mutex);
        ASSERT_TRUE(probe.cv.wait_for(lock, 5s, [&] { return probe.held > 0; }));
    }
    teardown = std::async(std::launch::async, [owned = std::move(context)]() mutable { owned.reset(); });
    EXPECT_EQ(teardown.wait_for(20ms), std::future_status::timeout);
    EXPECT_FALSE(weak.expired());
    probe.Release();
    {
        std::unique_lock lock(probe.mutex);
        ASSERT_TRUE(probe.cv.wait_for(lock, 5s, [&] { return probe.idleEntered; }));
        EXPECT_EQ(probe.concurrent, 0u);
        EXPECT_EQ(probe.submits, 0u);
        probe.releaseIdle = true;
        probe.cv.notify_all();
    }
    EXPECT_EQ(teardown.wait_for(5s), std::future_status::ready);
    EXPECT_TRUE(weak.expired());
}

TEST_F(D3D12FrameCompilerTest, CustomDeviceLossSurvivesCommandCloseFailure)
{
    class Callback final : public FrameCustomPassEncoder {
    public:
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            return FrameError{FrameErrorCode::DEVICE_LOST, "Custom device loss"};
        }
    };
    DxProbe probe(*device);
    Finally cleanup{[&] { context.reset(); }};
    probe.fault = DxProbe::Fault::END;
    FrameGraphBuilder builder;
    const auto      buffer = std::get<GraphBufferHandle>(builder.Import(StorageBufferOf(), CopyBufferState::COMMON, CopyBufferState::COMMON, false));
    FrameCustomPass pass;
    pass.encoder = std::make_shared<Callback>();
    pass.buffers.push_back({0, 0, {buffer, 0, 16}, 0, FrameAccessMode::WRITE, FrameBufferBindingKind::STORAGE});
    pass.sideEffect = true;
    builder.Custom(std::move(pass));
    const auto lease    = Begin();
    auto       compiled = context->Compile(lease, std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    const auto collected = Collect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<EncodingFailed>(collected));
    EXPECT_EQ(std::get<EncodingFailed>(collected).error.code, FrameErrorCode::DEVICE_LOST);
    EXPECT_TRUE(probe.injected);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryBeginSlot()));
}

TEST_F(D3D12FrameCompilerTest, CompileFailuresPreserveNativeErrorsAndCloseLostDevice)
{
    for (auto fault : {DxProbe::Fault::PIPELINE, DxProbe::Fault::TARGETS}) {
        for (HRESULT error : {E_OUTOFMEMORY, DXGI_ERROR_DEVICE_REMOVED}) {
            ResetContext(2, 1);
            DxProbe probe(*device);
            probe.fault          = fault;
            probe.compileFailure = error;
            auto [graph, buffer] = Graph(false);
            const auto lease     = Begin();
            auto       result    = context->Compile(lease, std::move(graph));
            ASSERT_TRUE(std::holds_alternative<FrameError>(result));
            EXPECT_EQ(std::get<FrameError>(result).cause.nativeCode, error);
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
            auto next = context->TryBeginSlot();
            if (error == DXGI_ERROR_DEVICE_REMOVED)
                EXPECT_TRUE(std::holds_alternative<FrameError>(next));
            else {
                ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(next));
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(std::get<DeviceFrameLease>(next))));
            }
            context.reset();
        }
    }
}

TEST_F(D3D12FrameCompilerTest, ComputeCreationPreservesNativeCauseAndAllowsOutOfMemoryRetry)
{
    for (const HRESULT failure : {E_OUTOFMEMORY, DXGI_ERROR_DEVICE_REMOVED}) {
        ResetContext(1, 1);
        auto shader = ComputeShaderOf();
        ASSERT_TRUE(shader);
        FrameGraphBuilder builder;
        const auto        output = std::get<GraphBufferHandle>(
            builder.Import(FrameGraphBuffer{StorageBufferOf(), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, false}));
        FrameComputePass compute;
        compute.shader   = shader;
        compute.dispatch = CmdDispatch{4, 1, 1};
        ComputeBindingDraft bindings;
        bindings.buffers.push_back({0, 0, {output, 0, 64}, 0, FrameAccessMode::WRITE});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(compute, std::move(bindings))));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute(std::move(compute))));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({output, 0, 64})));
        const auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
        DxProbe    probe(*device);
        probe.fault          = DxProbe::Fault::COMPUTE_PIPELINE;
        probe.compileFailure = failure;
        const auto lease     = Begin();
        auto       compiled  = context->Compile(lease, graph);
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        const auto &error = std::get<FrameError>(compiled);
        EXPECT_EQ(error.cause.nativeCode, failure);
        EXPECT_EQ(error.cause.code, failure == E_OUTOFMEMORY ? GpuErrorCode::OUT_OF_MEMORY : GpuErrorCode::DEVICE_LOST);
        EXPECT_EQ(probe.computePipelines, 1u);
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
        if (failure == E_OUTOFMEMORY) {
            Execute(graph);
            EXPECT_EQ(probe.computePipelines, 2u);
        } else {
            EXPECT_EQ(error.code, FrameErrorCode::COMPILE_FAILED);
            EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryBeginSlot()));
        }
    }
}

TEST_F(D3D12FrameCompilerTest, DirectComputeRejectsUnknownAndDifferentDeviceBeforeNativeCreation)
{
    DynamicModule library("Aurora.DX12");
    ASSERT_TRUE(library.Load());
    const auto create = library.GetAddress<Instance::Impl *(*)()>("CreateInstance");
    ASSERT_TRUE(create);
    const std::unique_ptr<Instance::Impl> backend(create());
    ASSERT_TRUE(backend);
    ASSERT_TRUE(backend->Init({"D3D12 foreign shader test", "SkyEngine", false, API::DX12}));
    const auto releaseDevice = [](Device *value) {
        if (value) {
            value->Shutdown();
            delete value;
        }
    };
    const std::unique_ptr<Device, decltype(releaseDevice)> otherDevice(backend->CreateDevice({}), releaseDevice);
    ASSERT_TRUE(otherDevice);
    const auto cs = CompileGpuFunction(*otherDevice, kGpuComputeSource, ShaderStageFlagBit::CS, "CSMain");
    ASSERT_TRUE(cs);
    Shader::Descriptor descriptor{};
    descriptor.cs = cs.Get();
    const ShaderPtr foreign(otherDevice->CreateShader(descriptor));
    ASSERT_TRUE(foreign);
    ASSERT_EQ(foreign->GetDevice(), otherDevice.get());
    ASSERT_NE(foreign->GetDevice(), device);
    const ShaderPtr unknown(new Shader());
    DxProbe         probe(*device);
    for (auto *shader : {foreign.Get(), unknown.Get(), static_cast<Shader *>(nullptr)}) {
        CounterPtr<ComputePipeline> pipeline(device->CreatePipelineState(ComputePipeline::Descriptor{shader}));
        EXPECT_FALSE(pipeline);
    }
    EXPECT_EQ(probe.computePipelines, 0u);
}

TEST_F(D3D12FrameCompilerTest, UnsupportedLocalReadAndForeignResourcesAreExplicit)
{
    FrameGraphBuilder builder;
    auto              input = ImageOf();
    input.initialized       = true;
    input.initial           = ImageLayout::COLOR_ATTACHMENT;
    const auto      image   = std::get<GraphImageHandle>(builder.Import(std::move(input)));
    FrameRasterPass pass;
    pass.color          = image;
    pass.load           = LoadOp::LOAD;
    pass.colorLocalRead = true;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(pass))));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(image)));
    const auto lease  = Begin();
    auto       result = context->Compile(lease, std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze()));
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    EXPECT_EQ(std::get<FrameError>(result).code, FrameErrorCode::UNSUPPORTED);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    auto [graph, output] = Graph(false);
    auto data            = graph->GetData();
    data.images[0].image = ImagePtr(new Image());
    const auto next      = Begin();
    result               = context->Compile(next, std::make_shared<const FrozenFrameGraph>(graph->GetId(), std::move(data)));
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    EXPECT_EQ(std::get<FrameError>(result).code, FrameErrorCode::INVALID_ARGUMENT);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(next)));
}

TEST_F(D3D12FrameCompilerTest, WrongContextRejectsWithoutConsumingParallelRecording)
{
    DxProbe probe(*device);
    auto [graph, buffer]                                  = Graph();
    const std::weak_ptr<const FrozenFrameGraph> weak      = graph;
    const auto                                  ticket    = Dispatch(std::move(graph));
    auto                                        collected = Collect(ticket);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto                                recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    const auto                         *original = recorded.get();
    std::unique_ptr<DeviceFrameContext> other(device->CreateFrameContext({1, 1, 101, 32}));
    ASSERT_TRUE(other);
    EXPECT_TRUE(std::holds_alternative<SubmissionRejected>(other->Submit(recorded)));
    EXPECT_EQ(recorded.get(), original);
    EXPECT_FALSE(weak.expired());
    EXPECT_EQ(probe.submits, 0u);
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->DiscardUnsubmitted(ticket.frame.lease)));
    const auto result = context->Submit(recorded);
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(result));
    EXPECT_EQ(std::get<SubmissionAccepted>(result).token.serial, 1u);
    EXPECT_EQ(probe.submits, 1u);
    EXPECT_EQ(probe.begun, 4u);
    Complete();
    EXPECT_TRUE(weak.expired());
}

TEST_F(D3D12FrameCompilerTest, DeadRasterIsCulledBeforeNativePipelineCreation)
{
    auto [graph, buffer]      = Graph(false);
    auto data                 = graph->GetData();
    auto dead                 = std::get<FrameRasterPass>(data.passes.front());
    dead.draws.front().shader = ShaderPtr(new Shader());
    data.passes.insert(data.passes.begin(), dead);
    graph               = std::make_shared<const FrozenFrameGraph>(graph->GetId(), std::move(data));
    const auto lease    = Begin();
    auto       compiled = context->Compile(lease, graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto        plan   = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    const auto *native = static_cast<const D3D12CompiledFrame *>(plan.get());
    ASSERT_EQ(native->encoder->tasks.size(), 2u);
    EXPECT_EQ(native->encoder->tasks[0].logicalPass, 1u);
    EXPECT_EQ(native->encoder->tasks[1].logicalPass, 2u);
    const auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto result = Collect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(result));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(result));
    EXPECT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    Complete();
}

TEST_F(D3D12FrameCompilerTest, ExportWithoutPassStillTransitionsImportedImage)
{
    auto              image = ImageOf();
    FrameGraphBuilder first;
    const auto        target = std::get<GraphImageHandle>(first.Import(image));
    FrameRasterPass   clear;
    clear.color = target;
    clear.clear = {0.f, 0.f, 1.f, 1.f};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(first.Raster(std::move(clear))));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(first.Export(target)));
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(first.Freeze()));

    image.initialized = true;
    image.initial     = ImageLayout::TRANSFER_SRC;
    image.final       = ImageLayout::COLOR_ATTACHMENT;
    FrameGraphBuilder boundary;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(boundary.Export(std::get<GraphImageHandle>(boundary.Import(image)))));
    auto compiled = context->Compile(Begin(), std::get<std::shared_ptr<const FrozenFrameGraph>>(boundary.Freeze()));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto        plan   = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    const auto *native = static_cast<const D3D12CompiledFrame *>(plan.get());
    ASSERT_EQ(native->encoder->tasks.size(), 1u);
    ASSERT_EQ(native->encoder->tasks[0].after.size(), 1u);
    EXPECT_EQ(native->encoder->tasks[0].after[0].Transition.StateBefore, D3D12_RESOURCE_STATE_COPY_SOURCE);
    EXPECT_EQ(native->encoder->tasks[0].after[0].Transition.StateAfter, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = Collect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recording = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recording)));
    Complete();

    image.initial = ImageLayout::COLOR_ATTACHMENT;
    image.final   = ImageLayout::TRANSFER_SRC;
    FrameGraphBuilder last;
    auto              buffer = Readback(last, std::get<GraphImageHandle>(last.Import(image)));
    Execute(std::get<std::shared_ptr<const FrozenFrameGraph>>(last.Freeze()));
    auto *pixels = buffer->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t i = 0; i < 256; ++i)
        EXPECT_EQ(pixels[i], i % 4 >= 2 ? 255 : 0);
    buffer->UnMap();
}

TEST_F(D3D12FrameCompilerTest, MsaaRgba16FloatResolveUsesActualFormatAndSplitsAliasedBarriers)
{
    FrameGraphBuilder builder;
    Image::Descriptor msaaDesc;
    msaaDesc.format  = PixelFormat::RGBA16_SFLOAT;
    msaaDesc.extent  = {4, 4, 1};
    msaaDesc.samples = SampleCount::X4;
    msaaDesc.usage   = ImageUsageFlagBit::RENDER_TARGET;
    const auto msaa  = std::get<GraphImageHandle>(builder.CreateTransient(msaaDesc));

    Image::Descriptor resolvedDesc;
    resolvedDesc.format = PixelFormat::RGBA16_SFLOAT;
    resolvedDesc.extent = {4, 4, 1};
    resolvedDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    const auto resolved = std::get<GraphImageHandle>(builder.CreateTransient(resolvedDesc));

    FrameRasterPass pass;
    pass.color        = msaa;
    pass.load         = LoadOp::CLEAR;
    pass.store        = StoreOp::DONT_CARE;
    pass.clear        = {1.f, 0.5f, 0.25f, 1.f};
    pass.colorResolve = RasterColorResolve{resolved};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(pass))));

    Buffer::Descriptor readbackDesc;
    readbackDesc.size   = 4 * 4 * 8;
    readbackDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    readbackDesc.memory = MemoryType::GPU_TO_CPU;
    auto       readback = BufferPtr(device->CreateBuffer(readbackDesc));
    ASSERT_TRUE(readback);
    const auto dst = std::get<GraphBufferHandle>(builder.Import(readback, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
    BufferImageCopyPass copy;
    copy.buffer             = dst;
    copy.image              = resolved;
    copy.direction          = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.imageExtent = {4, 4, 1};
    copy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(copy)));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({dst, 0, readbackDesc.size})));

    auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    const auto lease = Begin();
    auto compiled    = context->Compile(lease, graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    const auto *native = static_cast<const D3D12CompiledFrame *>(plan.get());
    bool foundResolve  = false;
    for (const auto &task : native->encoder->tasks) {
        if (const auto *step = std::get_if<D3D12ColorResolveStep>(&task.operation)) {
            EXPECT_EQ(step->format, DXGI_FORMAT_R16G16B16A16_FLOAT);
            foundResolve = true;
        }
    }
    EXPECT_TRUE(foundResolve);
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = Collect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    Complete();
    const auto *halfData = reinterpret_cast<const uint16_t *>(readback->Map());
    ASSERT_TRUE(halfData);
    // FP16 encodings: 1.0=0x3C00, 0.5=0x3800, 0.25=0x3400.
    for (uint32_t px = 0; px < 16; ++px) {
        EXPECT_EQ(halfData[px * 4 + 0], 0x3C00u);
        EXPECT_EQ(halfData[px * 4 + 1], 0x3800u);
        EXPECT_EQ(halfData[px * 4 + 2], 0x3400u);
        EXPECT_EQ(halfData[px * 4 + 3], 0x3C00u);
    }
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, SameLeaseCancelAndRetryResetsWorkerPoolsAndTransientReuse)
{
    ResetContext(2, 2);
    auto [graph, readback] = Graph();
    const auto lease       = Begin();
    for (uint32_t retry = 0; retry < 6; ++retry) {
        auto compiled = context->Compile(lease, graph);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled)) << retry;
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched)) << retry;
        const auto ticket = std::get<EncodingTicket>(dispatched);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(context->Cancel(ticket))) << retry;
        auto collected = Collect(ticket);
        ASSERT_TRUE(std::holds_alternative<EncodingCancelled>(collected)) << retry;
    }
    const auto runFrame = [&](const DeviceFrameLease &activeLease, const std::shared_ptr<const FrozenFrameGraph> &activeGraph) {
        auto compiled = context->Compile(activeLease, activeGraph);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        auto collected = Collect(std::get<EncodingTicket>(dispatched));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
        Complete();
    };
    runFrame(lease, graph);

    // Cross-frame transient reuse: Frame 1 elides Finish() and commits COPY_SOURCE; Frame 2 reuses it with zero barrier errors.
    auto buildTransientGraph = [&]() {
        FrameGraphBuilder builder;
        Image::Descriptor desc;
        desc.format    = PixelFormat::RGBA8_UNORM;
        desc.extent    = {4, 4, 1};
        desc.usage     = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
        const auto img = std::get<GraphImageHandle>(builder.CreateTransient(desc));
        FrameRasterPass clear;
        clear.color = img;
        clear.clear = {0.f, 1.f, 0.f, 1.f};
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(clear)));
        const auto outBuf = BufferOf(false, 4 * 4 * 4);
        EXPECT_TRUE(outBuf);
        const auto dst = std::get<GraphBufferHandle>(builder.Import(outBuf, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
        BufferImageCopyPass copy;
        copy.buffer             = dst;
        copy.image              = img;
        copy.direction          = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent = {4, 4, 1};
        copy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(copy)));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({dst, 0, 4 * 4 * 4})));
        return std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    };
    runFrame(Begin(), buildTransientGraph());
    const auto reusesBefore = device->GetTransientPool().GetStats().reuses;
    runFrame(Begin(), buildTransientGraph());
    EXPECT_GT(device->GetTransientPool().GetStats().reuses, reusesBefore);
}

TEST_F(D3D12FrameCompilerTest, DontCareRasterThenPartialCopyPreservesRenderedPixels)
{
    FrameGraphBuilder builder;
    Image::Descriptor targetDesc;
    targetDesc.format = PixelFormat::RGBA8_UNORM;
    targetDesc.extent = {4, 4, 1};
    targetDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC | ImageUsageFlagBit::TRANSFER_DST;
    const auto target = std::get<GraphImageHandle>(builder.CreateTransient(targetDesc));

    const auto redShader = ShaderOf(false);
    ASSERT_TRUE(redShader);
    FrameRasterPass render;
    render.color      = target;
    render.load       = LoadOp::DONT_CARE;
    render.store      = StoreOp::STORE;
    render.sideEffect = true;
    RasterDraw draw;
    draw.shader  = redShader;
    draw.command = {3, 1, 0, 0};
    render.draws.push_back(std::move(draw));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(render))));

    const auto patchBuf = BufferOf(true, 256);
    ASSERT_TRUE(patchBuf);
    auto *patchBytes = patchBuf->Map();
    ASSERT_TRUE(patchBytes);
    for (uint32_t i = 0; i < 4; ++i) {
        patchBytes[i * 4 + 0] = 0;
        patchBytes[i * 4 + 1] = 255;
        patchBytes[i * 4 + 2] = 0;
        patchBytes[i * 4 + 3] = 255;
    }
    patchBuf->UnMap();
    const auto src = std::get<GraphBufferHandle>(builder.Import(patchBuf, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true));
    BufferImageCopyPass patchCopy;
    patchCopy.buffer             = src;
    patchCopy.image              = target;
    patchCopy.direction          = ImageCopyDirection::BUFFER_TO_IMAGE;
    patchCopy.region.imageOffset = {0, 0, 0};
    patchCopy.region.imageExtent = {2, 2, 1};
    patchCopy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(patchCopy)));

    const auto readback = BufferOf(false, 2 * 2 * 4);
    ASSERT_TRUE(readback);
    const auto dst = std::get<GraphBufferHandle>(builder.Import(readback, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
    BufferImageCopyPass readCopy;
    readCopy.buffer             = dst;
    readCopy.image              = target;
    readCopy.direction          = ImageCopyDirection::IMAGE_TO_BUFFER;
    readCopy.region.imageOffset = {0, 0, 0};
    readCopy.region.imageExtent = {2, 2, 1};
    readCopy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(readCopy)));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({dst, 0, 2 * 2 * 4})));

    auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    Execute(graph, [](const D3D12CompiledFrame &plan) {
        ASSERT_GE(plan.encoder->tasks.size(), 2u);
        // Pass 0 (DONT_CARE) discards once to initialize metadata; Pass 1 (partial copy) must NOT discard again.
        EXPECT_EQ(plan.encoder->tasks[0].initializeImages.size(), 1u);
        EXPECT_TRUE(plan.encoder->tasks[1].initializeImages.empty());
    });
    const auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    for (uint32_t px = 0; px < 4; ++px) {
        EXPECT_EQ(pixels[px * 4 + 0], 0u) << px;
        EXPECT_EQ(pixels[px * 4 + 1], 255u) << px;
        EXPECT_EQ(pixels[px * 4 + 2], 0u) << px;
        EXPECT_EQ(pixels[px * 4 + 3], 255u) << px;
    }
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, ComputePassAllowsParallelRasterEncoding)
{
    ResetContext(2, 2);
    const auto function = CompileGpuFunction(*device, kGpuComputeUniformSource, ShaderStageFlagBit::CS, "CSMain");
    ASSERT_TRUE(function);
    Shader::Descriptor csDesc{};
    csDesc.cs        = function.Get();
    auto computeShdr = ShaderPtr(device->CreateShader(csDesc));
    ASSERT_TRUE(computeShdr);
    auto [computeGraph, computeReadback] = ComputeUniformGraph(*device, std::move(computeShdr), false);
    ASSERT_TRUE(computeGraph);
    ASSERT_TRUE(computeReadback);

    auto data = computeGraph->GetData();
    auto target = ImageOf();
    ASSERT_TRUE(target.image);
    const uint32_t imageIndex = static_cast<uint32_t>(data.images.size());
    data.images.push_back(target);
    const auto rasterShader = ShaderOf(true);
    ASSERT_TRUE(rasterShader);
    FrameRasterPass raster;
    raster.color      = {computeGraph->GetId(), imageIndex};
    raster.sideEffect = true;
    for (uint32_t i = 0; i < 40; ++i) {
        RasterDraw draw;
        draw.shader  = rasterShader;
        draw.command = {3, 1, 0, i};
        raster.draws.push_back(std::move(draw));
    }
    data.passes.push_back(std::move(raster));
    const auto combined = std::make_shared<const FrozenFrameGraph>(computeGraph->GetId(), std::move(data));

    Execute(combined, [&](const D3D12CompiledFrame &plan) {
        EXPECT_FALSE(plan.coordinatorOnly);
        EXPECT_GE(plan.encoder->tasks.size(), 2u);
        EXPECT_GE(plan.encoder->batches.size(), 2u);
    });
}

TEST_F(D3D12FrameCompilerTest, SmallFrameUsesInlineFastPathAndEncodingWakeupFires)
{
    ResetContext(2, 2);
    {
        DxProbe probe(*device);
        auto [smallGraph, buffer] = Graph(false);
        Execute(std::move(smallGraph), [](const D3D12CompiledFrame &plan) {
            EXPECT_EQ(plan.encoder->batches.size(), 1u);
        });
        EXPECT_EQ(probe.begun, 1u);
        EXPECT_EQ(probe.threads.size(), 1u);
        EXPECT_TRUE(probe.threads.contains(probe.coordinator));
    }
    std::promise<void> woken;
    auto               wokenFuture = woken.get_future();
    std::atomic_uint32_t wakeupCount{0};
    context->SetEncodingWakeup([&]() {
        if (wakeupCount.fetch_add(1, std::memory_order_relaxed) == 0)
            woken.set_value();
    });
    auto [heavyGraph, buffer] = Graph(true);
    const auto ticket         = Dispatch(std::move(heavyGraph));
    ASSERT_EQ(wokenFuture.wait_for(5s), std::future_status::ready);
    EXPECT_EQ(wakeupCount.load(), 1u);
    auto collected = context->TryCollect(ticket);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    Complete();
}

TEST_F(D3D12FrameCompilerTest, MrtMixedFormatsIndependentBlendsAndResolveSerialAndParallel)
{
    const auto vs  = CompileGpuFunction(*device, kGpuMrt4Source, ShaderStageFlagBit::VS, "VSMain");
    const auto fs4 = CompileGpuFunction(*device, kGpuMrt4Source, ShaderStageFlagBit::FS, "FSMrt4");
    const auto fs2 = CompileGpuFunction(*device, kGpuMrt4Source, ShaderStageFlagBit::FS, "FSMrt2");
    ASSERT_TRUE(vs && fs4 && fs2);
    Shader::Descriptor desc4{};
    desc4.vs = vs.Get();
    desc4.ps = fs4.Get();
    ShaderPtr mrt4Shader(device->CreateShader(desc4));
    Shader::Descriptor desc2{};
    desc2.vs = vs.Get();
    desc2.ps = fs2.Get();
    ShaderPtr mrt2Shader(device->CreateShader(desc2));
    ASSERT_TRUE(mrt4Shader && mrt2Shader);

    for (const uint32_t workers : {1u, 3u}) {
        SCOPED_TRACE(workers);
        ResetContext(2, workers, 8);

        FrameGraphBuilder builder;
        const auto makeRt = [&](PixelFormat fmt, SampleCount samples = SampleCount::X1) {
            Image::Descriptor d;
            d.format  = fmt;
            d.extent  = {8, 8, 1};
            d.samples = samples;
            d.usage   = samples == SampleCount::X1 ? (ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC)
                                                   : ImageUsageFlags(ImageUsageFlagBit::RENDER_TARGET);
            return std::get<GraphImageHandle>(builder.CreateTransient(d));
        };
        const auto rt0 = makeRt(PixelFormat::RGBA16_SFLOAT);
        const auto rt1 = makeRt(PixelFormat::R32_SFLOAT);
        const auto rt2 = makeRt(PixelFormat::RG16_SFLOAT);
        const auto rt3 = makeRt(PixelFormat::R8_UNORM);

        FrameRasterPass mrtPass;
        mrtPass.colors = {
            RasterColorAttachment{.image = rt0, .load = LoadOp::CLEAR, .store = StoreOp::STORE, .clear = {0.f, 0.f, 0.f, 0.f}},
            RasterColorAttachment{.image = rt1, .load = LoadOp::CLEAR, .store = StoreOp::STORE, .clear = {0.f, 0.f, 0.f, 0.f}},
            RasterColorAttachment{.image = rt2, .load = LoadOp::CLEAR, .store = StoreOp::STORE, .clear = {0.f, 0.f, 0.f, 0.f}},
            RasterColorAttachment{.image = rt3, .load = LoadOp::CLEAR, .store = StoreOp::STORE, .clear = {0.f, 0.f, 0.f, 0.f}},
        };
        BlendState additiveRed{};
        additiveRed.blendEn      = true;
        additiveRed.writeMask    = 0x1;
        additiveRed.srcColor     = BlendFactor::ONE;
        additiveRed.dstColor     = BlendFactor::ONE;
        additiveRed.colorBlendOp = BlendOp::ADD;
        BlendState replace{};
        for (uint32_t i = 0; i < 40; ++i) {
            RasterDraw draw;
            draw.shader      = mrt4Shader;
            draw.command     = {3, 1, 0, i};
            draw.blendStates = {additiveRed, replace, replace, replace};
            mrtPass.draws.push_back(std::move(draw));
        }
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(mrtPass))));

        const auto msaa0 = makeRt(PixelFormat::RGBA8_UNORM, SampleCount::X4);
        const auto msaa1 = makeRt(PixelFormat::RGBA8_UNORM, SampleCount::X4);
        const auto res0  = makeRt(PixelFormat::RGBA8_UNORM, SampleCount::X1);
        const auto res1  = makeRt(PixelFormat::RGBA8_UNORM, SampleCount::X1);
        FrameRasterPass msaaPass;
        msaaPass.colors = {
            RasterColorAttachment{.image = msaa0, .load = LoadOp::CLEAR, .store = StoreOp::DONT_CARE, .resolve = RasterColorResolve{res0}},
            RasterColorAttachment{.image = msaa1, .load = LoadOp::CLEAR, .store = StoreOp::DONT_CARE, .resolve = RasterColorResolve{res1}},
        };
        msaaPass.draws.push_back({mrt2Shader, {}, {3, 1, 0, 0}, {}});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(msaaPass))));

        const auto readOnePixel = [&](GraphImageHandle img, uint64_t bytes) {
            auto       buf = BufferOf(false, 512);
            const auto h   = std::get<GraphBufferHandle>(builder.Import(buf, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
            BufferImageCopy region{};
            region.imageOffset     = {2, 2, 0};
            region.imageExtent     = {1, 1, 1};
            region.subRange.layers = 1;
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(BufferImageCopyPass{h, img, region, ImageCopyDirection::IMAGE_TO_BUFFER})));
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{h, 0, bytes})));
            return buf;
        };
        auto rb0   = readOnePixel(rt0, 8);
        auto rb1   = readOnePixel(rt1, 4);
        auto rb2   = readOnePixel(rt2, 4);
        auto rb3   = readOnePixel(rt3, 1);
        auto rbMs0 = readOnePixel(res0, 4);
        auto rbMs1 = readOnePixel(res1, 4);

        auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
        Execute(std::move(graph), [&](const D3D12CompiledFrame &plan) {
            EXPECT_FALSE(plan.coordinatorOnly);
            if (workers > 1)
                EXPECT_GE(plan.encoder->batches.size(), 2u);
        });

        const auto *p0 = rb0->Map();
        ASSERT_TRUE(p0);
        uint16_t h0[4]{};
        std::memcpy(h0, p0, sizeof(h0));
        rb0->UnMap();
        EXPECT_NEAR(HalfToFloat(h0[0]), 0.80f, 0.02f);
        EXPECT_NEAR(HalfToFloat(h0[1]), 0.0f, 0.001f);
        EXPECT_NEAR(HalfToFloat(h0[2]), 0.0f, 0.001f);
        EXPECT_NEAR(HalfToFloat(h0[3]), 0.0f, 0.001f);

        const auto *p1 = rb1->Map();
        ASSERT_TRUE(p1);
        float v1 = 0.f;
        std::memcpy(&v1, p1, sizeof(v1));
        rb1->UnMap();
        EXPECT_NEAR(v1, 0.625f, 1e-4f);

        const auto *p2 = rb2->Map();
        ASSERT_TRUE(p2);
        uint16_t h2[2]{};
        std::memcpy(h2, p2, sizeof(h2));
        rb2->UnMap();
        EXPECT_NEAR(HalfToFloat(h2[0]), 0.25f, 0.01f);
        EXPECT_NEAR(HalfToFloat(h2[1]), 0.75f, 0.01f);

        const auto *p3 = rb3->Map();
        ASSERT_TRUE(p3);
        EXPECT_NEAR(float(p3[0]), 128.f, 2.f);
        rb3->UnMap();

        const auto *pm0 = rbMs0->Map();
        ASSERT_TRUE(pm0);
        EXPECT_EQ(pm0[0], 255u);
        EXPECT_EQ(pm0[1], 0u);
        EXPECT_EQ(pm0[2], 0u);
        rbMs0->UnMap();
        const auto *pm1 = rbMs1->Map();
        ASSERT_TRUE(pm1);
        EXPECT_EQ(pm1[0], 0u);
        EXPECT_EQ(pm1[1], 255u);
        EXPECT_EQ(pm1[2], 0u);
        rbMs1->UnMap();
    }
}

TEST_F(D3D12FrameCompilerTest, ReadOnlyDepthCoSamplingAndClearImageSerialAndParallel)
{
    const auto vsEq  = CompileGpuFunction(*device, kGpuReadOnlyDepthSource, ShaderStageFlagBit::VS, "VSMain");
    const auto vsFar = CompileGpuFunction(*device, kGpuReadOnlyDepthSource, ShaderStageFlagBit::VS, "VSFar");
    const auto fs    = CompileGpuFunction(*device, kGpuReadOnlyDepthSource, ShaderStageFlagBit::FS, "PSMain");
    ASSERT_TRUE(vsEq && vsFar && fs);
    Shader::Descriptor dEq{};
    dEq.vs = vsEq.Get();
    dEq.ps = fs.Get();
    ShaderPtr eqShader(device->CreateShader(dEq));
    Shader::Descriptor dFar{};
    dFar.vs = vsFar.Get();
    dFar.ps = fs.Get();
    ShaderPtr farShader(device->CreateShader(dFar));
    ASSERT_TRUE(eqShader && farShader);

    for (const uint32_t workers : {1u, 3u}) {
        SCOPED_TRACE(workers);
        ResetContext(2, workers, 8);

        FrameGraphBuilder builder;
        Image::Descriptor depthDesc;
        depthDesc.format = PixelFormat::D32;
        depthDesc.extent = {8, 8, 1};
        depthDesc.usage  = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
        const auto depthImg = std::get<GraphImageHandle>(builder.CreateTransient(depthDesc));

        Image::Descriptor colorDesc;
        colorDesc.format = PixelFormat::RGBA8_UNORM;
        colorDesc.extent = {8, 8, 1};
        colorDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
        const auto colorImg = std::get<GraphImageHandle>(builder.CreateTransient(colorDesc));
        const auto deadImg  = std::get<GraphImageHandle>(builder.CreateTransient(colorDesc));

        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
            builder.ClearImage(ClearImagePass{.image = depthImg, .depth = 0.5f, .profileLabel = "test.clear.depth"})));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
            builder.ClearImage(ClearImagePass{.image = colorImg, .color = {0.f, 1.f, 0.f, 1.f}, .profileLabel = "test.clear.color"})));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
            builder.ClearImage(ClearImagePass{.image = deadImg, .color = {1.f, 1.f, 0.f, 1.f}})));

        FrameRasterPass pass;
        pass.color = colorImg;
        pass.load  = LoadOp::LOAD;
        pass.depth = RasterDepthAttachment{.image = depthImg, .load = LoadOp::LOAD, .store = StoreOp::STORE, .readOnly = true};
        for (uint32_t i = 0; i < 40; ++i) {
            RasterDraw draw;
            draw.shader  = eqShader;
            draw.command = {3, 1, 0, i};
            draw.depth   = {.test = true, .write = false, .compare = CompareOp::EQUAL};
            RasterBindingDraft bindings;
            bindings.images.push_back({0, 0, depthImg, {}});
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
            pass.draws.push_back(std::move(draw));
        }
        {
            RasterDraw farDraw;
            farDraw.shader  = farShader;
            farDraw.command = {3, 1, 0, 40};
            farDraw.depth   = {.test = true, .write = false, .compare = CompareOp::LESS};
            RasterBindingDraft bindings;
            bindings.images.push_back({0, 0, depthImg, {}});
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(farDraw, std::move(bindings))));
            pass.draws.push_back(std::move(farDraw));
        }
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(pass))));

        auto            readback = BufferOf(false, 512);
        const auto      rbH      = std::get<GraphBufferHandle>(builder.Import(readback, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
        BufferImageCopy region{};
        region.imageOffset     = {2, 2, 0};
        region.imageExtent     = {1, 1, 1};
        region.subRange.layers = 1;
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
            builder.Copy(BufferImageCopyPass{rbH, colorImg, region, ImageCopyDirection::IMAGE_TO_BUFFER})));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{rbH, 0, 4})));

        auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
        Execute(std::move(graph), [&](const D3D12CompiledFrame &plan) {
            EXPECT_FALSE(plan.coordinatorOnly);
            if (workers > 1)
                EXPECT_GE(plan.encoder->batches.size(), 2u);
        });

        const auto *px = readback->Map();
        ASSERT_TRUE(px);
        EXPECT_NEAR(float(px[0]), 128.f, 2.f);
        EXPECT_EQ(px[1], 0u);
        EXPECT_NEAR(float(px[2]), 128.f, 2.f);
        EXPECT_EQ(px[3], 255u);
        readback->UnMap();
    }
}

TEST_F(D3D12FrameCompilerTest, CustomPassCoexistsWithParallelRasterBatches)
{
    ResetContext(3, 2, 16);
    const auto red   = ShaderOf(false);
    const auto green = ShaderOf(true);
    ASSERT_TRUE(red && green);

    class NoOpCustomEncoder final : public FrameCustomPassEncoder {
    public:
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            return FrameOperationComplete{};
        }
    };

    FrameGraphBuilder builder;
    const auto        image = std::get<GraphImageHandle>(builder.Import(ImageOf()));
    FrameCustomPass   custom;
    custom.name         = "dx12.custom.boundary";
    custom.profileLabel = "dx12.custom";
    custom.encoder      = std::make_shared<NoOpCustomEncoder>();
    custom.sideEffect   = true;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Custom(std::move(custom))));

    FrameRasterPass raster;
    raster.color        = image;
    raster.profileLabel = "dx12.parallel.raster";
    for (uint32_t i = 0; i < 65; ++i)
        raster.draws.push_back({i == 64 ? green : red, {}, {3, 1, 0, i}, {}});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(raster))));
    auto readback = Readback(builder, image);
    auto graph    = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());

    const auto lease    = Begin();
    auto       compiled = context->Compile(lease, graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto  plan    = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto &d3dPlan = static_cast<const D3D12CompiledFrame &>(*plan);
    EXPECT_FALSE(d3dPlan.coordinatorOnly);
    ASSERT_GE(d3dPlan.encoder->batches.size(), 3u);
    uint32_t coordBatches    = 0;
    uint32_t parallelBatches = 0;
    for (const auto &batch : d3dPlan.encoder->batches) {
        if (batch.coordinatorOnly)
            ++coordBatches;
        else
            ++parallelBatches;
    }
    EXPECT_GE(coordBatches, 1u);
    EXPECT_GE(parallelBatches, 2u);

    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    const auto collect = [&](EncodingTicket ticket) -> FrameCollectResult {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        auto       result   = context->TryCollect(ticket);
        while (std::holds_alternative<FramePending>(result) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
            result = context->TryCollect(ticket);
        }
        return result;
    };
    auto collected = collect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    std::array<FrameCompletion, 1> completions;
    {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        size_t     got      = 0;
        while (!got && std::chrono::steady_clock::now() < deadline) {
            got = context->PollCompleted(completions);
            if (!got)
                std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(got, 1u);
    }
    ASSERT_EQ(completions[0].status, FrameCompletionStatus::COMPLETE);
    EXPECT_GE(completions[0].telemetry.encodeBatches, 3u);
    EXPECT_FALSE(completions[0].telemetry.encodeSerialFallback);
    EXPECT_EQ(completions[0].telemetry.customPasses, 1u);
    EXPECT_EQ(completions[0].telemetry.rasterPasses, 1u);
    EXPECT_EQ(completions[0].telemetry.drawCalls, 65u);

    const auto *px = readback->Map();
    ASSERT_TRUE(px);
    EXPECT_EQ(px[0], 0u);
    EXPECT_EQ(px[1], 255u);
    EXPECT_EQ(px[2], 0u);
    EXPECT_EQ(px[3], 255u);
    readback->UnMap();
}

TEST_F(D3D12FrameCompilerTest, DynamicGpuProfilingToggleAndAllPassTypesTelemetry)
{
    DeviceFrameContextInitInfo ctxInfo{};
    ctxInfo.inflightNum          = 2;
    ctxInfo.parallelNum          = 2;
    ctxInfo.deviceEpoch          = 101;
    ctxInfo.maxRecordingsPerSlot = 8;
    ctxInfo.gpuProfiling         = false;
    context.reset(device->CreateFrameContext(ctxInfo));
    ASSERT_TRUE(context);
    EXPECT_FALSE(context->IsGpuProfilingEnabled());

    const auto computeShader = ComputeShaderOf();
    const auto drawShader    = ShaderOf(true);
    ASSERT_TRUE(computeShader && drawShader);

    class NoOpCustomEncoder final : public FrameCustomPassEncoder {
    public:
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            return FrameOperationComplete{};
        }
    };

    const auto buildAllPasses = [&]() {
        FrameGraphBuilder builder;
        auto              dstBuf = StorageBufferOf();
        auto              bufRb  = BufferOf(false, 256);
        auto              rbBuf  = BufferOf(false, 256);
        const auto        storH  = std::get<GraphBufferHandle>(builder.Import(dstBuf, CopyBufferState::COMMON, CopyBufferState::COMMON, false));
        const auto        bufRbH = std::get<GraphBufferHandle>(builder.Import(bufRb, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
        const auto        rbH    = std::get<GraphBufferHandle>(builder.Import(rbBuf, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false));
        const auto        imgH   = std::get<GraphImageHandle>(builder.Import(ImageOf()));

        ClearImagePass clearPass;
        clearPass.image        = imgH;
        clearPass.color        = ClearValue{0.f, 0.f, 1.f, 1.f};
        clearPass.profileLabel = "prof.clear";
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.ClearImage(clearPass)));

        FrameComputePass comp;
        comp.shader       = computeShader;
        comp.dispatch     = CmdDispatch{4, 1, 1};
        comp.profileLabel = "prof.compute";
        ComputeBindingDraft cb;
        cb.buffers.push_back({0, 0, {storH, 0, 64}, 0, FrameAccessMode::WRITE});
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(comp, std::move(cb))));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute(std::move(comp))));

        BufferCopyPass bufCopy{storH, bufRbH, 0, 0, 64};
        bufCopy.profileLabel = "prof.bufcopy";
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(bufCopy)));

        FrameRasterPass raster;
        raster.color        = imgH;
        raster.load         = LoadOp::LOAD;
        raster.profileLabel = "prof.raster";
        raster.draws.push_back({drawShader, {}, {3, 1, 0, 0}, {}});
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(raster))));

        FrameCustomPass custom;
        custom.name         = "custom.noop";
        custom.profileLabel = "prof.custom";
        custom.encoder      = std::make_shared<NoOpCustomEncoder>();
        custom.sideEffect   = true;
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Custom(std::move(custom))));

        BufferImageCopy region{};
        region.subRange.layers = 1;
        region.imageExtent     = {8, 8, 1};
        BufferImageCopyPass imgCopy{rbH, imgH, region, ImageCopyDirection::IMAGE_TO_BUFFER};
        imgCopy.profileLabel = "prof.imgcopy";
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(imgCopy)));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{bufRbH, 0, 64})));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(GraphBufferExport{rbH, 0, 256})));
        return std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    };

    const auto run = [&](const std::shared_ptr<const FrozenFrameGraph> &graph) -> FrameCompletion {
        const auto lease    = Begin();
        auto       compiled = context->Compile(lease, graph);
        EXPECT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled))
            << (std::holds_alternative<FrameError>(compiled) ? std::get<FrameError>(compiled).message : "no-work");
        if (!std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled))
            return {};
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = context->Dispatch(plan);
        EXPECT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        auto       collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        while (std::holds_alternative<FramePending>(collected) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
            collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        }
        EXPECT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        EXPECT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
        std::array<FrameCompletion, 1> completed;
        while (std::chrono::steady_clock::now() < deadline) {
            if (context->PollCompleted(completed))
                return completed[0];
            std::this_thread::sleep_for(1ms);
        }
        ADD_FAILURE() << "Completion timed out";
        return {};
    };

    const auto off1 = run(buildAllPasses());
    ASSERT_EQ(off1.status, FrameCompletionStatus::COMPLETE);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(off1.gpuProfile));

    ASSERT_TRUE(context->SetGpuProfilingEnabled(true));
    EXPECT_TRUE(context->IsGpuProfilingEnabled());
    const auto on = run(buildAllPasses());
    ASSERT_EQ(on.status, FrameCompletionStatus::COMPLETE);
    const auto *profile = std::get_if<FrameGpuProfile>(&on.gpuProfile);
    ASSERT_NE(profile, nullptr);
    EXPECT_TRUE(std::isfinite(profile->totalMilliseconds));
    EXPECT_GE(profile->totalMilliseconds, 0.0);
    for (const char *expectedLabel : {"prof.clear", "prof.bufcopy", "prof.compute", "prof.raster", "prof.custom", "prof.imgcopy"}) {
        const auto found = std::ranges::find_if(profile->intervals, [&](const auto &i) { return i.label == expectedLabel; });
        ASSERT_NE(found, profile->intervals.end()) << "Missing GPU interval: " << expectedLabel;
        EXPECT_TRUE(std::isfinite(found->milliseconds));
        EXPECT_GE(found->milliseconds, 0.0);
    }
    EXPECT_EQ(on.telemetry.rasterPasses, 1u);
    EXPECT_EQ(on.telemetry.computePasses, 1u);
    EXPECT_EQ(on.telemetry.copyPasses, 2u);
    EXPECT_EQ(on.telemetry.clearPasses, 1u);
    EXPECT_EQ(on.telemetry.customPasses, 1u);
    EXPECT_GT(on.telemetry.barriers, 0u);
    EXPECT_GT(on.telemetry.psoHits + on.telemetry.psoMisses, 0u);

    ASSERT_TRUE(context->SetGpuProfilingEnabled(false));
    EXPECT_FALSE(context->IsGpuProfilingEnabled());
    const auto off2 = run(buildAllPasses());
    ASSERT_EQ(off2.status, FrameCompletionStatus::COMPLETE);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(off2.gpuProfile));
}
