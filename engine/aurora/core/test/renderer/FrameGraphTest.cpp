#include "GpuTestSupport.h"

#include "graph/FrameGraphBuilder.h"
#include <D3D12Device.h>
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/rdg/FrameBindingLookup.h>
#include <aurora/rdg/FrameBindings.h>
#include <common/FrameObjectCache.h>

namespace {
    class AnalysisCustomEncoder final : public FrameCustomPassEncoder {
    public:
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            return FrameOperationComplete{};
        }
    };
    class CopyGraph : public testing::TestWithParam<API> {
    protected:
        void SetUp() override
        {
            ASSERT_TRUE(ResetDevice(true));
        }
        bool ResetDevice(bool dynamicRendering)
        {
            context.reset();
            if (device) {
                gputest::ReleaseSharedDevice(device);
                device = nullptr;
            }
            device = gputest::AcquireSharedDevice(GetParam(), dynamicRendering);
            if (!device)
                return false;
            context.reset(device->CreateFrameContext({2, 1, 61, 2}));
            return context != nullptr;
        }
        void TearDown() override
        {
            context.reset();
            gputest::ReleaseSharedDevice(device);
            device = nullptr;
        }
        BufferPtr BufferOf(MemoryType memory, BufferUsageFlags usage, uint64_t size = 64)
        {
            Buffer::Descriptor desc;
            desc.size   = size;
            desc.memory = memory;
            desc.usage  = usage;
            return BufferPtr(device->CreateBuffer(desc));
        }
        GraphBufferHandle Import(FrameGraphBuilder &builder, BufferPtr buffer, CopyBufferState state, bool initialized)
        {
            auto result = builder.Import(std::move(buffer), state, state, initialized);
            if (auto *handle = std::get_if<GraphBufferHandle>(&result))
                return *handle;
            ADD_FAILURE() << "Import failed";
            return {};
        }
        std::shared_ptr<const FrozenFrameGraph> Freeze(FrameGraphBuilder &builder)
        {
            auto result = builder.Freeze();
            if (auto *graph = std::get_if<std::shared_ptr<const FrozenFrameGraph>>(&result))
                return std::move(*graph);
            ADD_FAILURE() << "Freeze failed";
            return {};
        }
        DeviceFrameLease Begin()
        {
            auto result = context->TryBeginSlot();
            if (auto *lease = std::get_if<DeviceFrameLease>(&result))
                return *lease;
            ADD_FAILURE() << "Begin failed";
            return {};
        }
        std::shared_ptr<const FrozenFrameGraph> SimpleGraph(bool exported = true)
        {
            FrameGraphBuilder builder;
            auto source      = Import(builder, BufferOf(MemoryType::CPU_ONLY, BufferUsageFlagBit::TRANSFER_SRC), CopyBufferState::HOST_WRITE, true);
            auto destination = Import(builder, BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_DST), CopyBufferState::COMMON, false);
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({source, destination, 0, 0, 64})));
            if (exported)
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({destination, 0, 64})));
            return Freeze(builder);
        }
        std::vector<FrameCompletion> Collect(size_t expected)
        {
            std::vector<FrameCompletion> result;
            const auto                   start    = std::chrono::steady_clock::now();
            const auto                   deadline = start + 5s;
            while (result.size() < expected && std::chrono::steady_clock::now() < deadline) {
                std::array<FrameCompletion, 1> output;
                if (context->PollCompleted(output))
                    result.push_back(std::move(output[0]));
                else
                    gputest::PollWait(start);
            }
            return result;
        }
        Device                             *device = nullptr;
        std::unique_ptr<DeviceFrameContext> context;
    };
    VkResult VKAPI_PTR RejectGraphBegin(VkCommandBuffer, const VkCommandBufferBeginInfo *)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
} // namespace

TEST_P(CopyGraph, ResourceFreeCustomExecutesAndRetainsCallbackUntilRetirement)
{
    class Callback final : public FrameCustomPassEncoder {
    public:
        mutable uint32_t     calls = 0;
        bool                 fail  = false;
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            ++calls;
            if (fail)
                return FrameError{FrameErrorCode::ENCODE_FAILED, "Resource-free custom failure"};
            return FrameOperationComplete{};
        }
    };
    for (bool fail : {true, false}) {
        auto first  = std::make_shared<Callback>();
        auto second = std::make_shared<Callback>();
        first->fail = fail;
        FrameGraphData data;
        for (const auto &callback : {first, second}) {
            FrameCustomPass pass;
            pass.encoder    = callback;
            pass.sideEffect = true;
            data.passes.emplace_back(std::move(pass));
        }
        const auto lease    = Begin();
        auto       compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(1, std::move(data)));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        EXPECT_EQ(first->calls, 1u);
        EXPECT_EQ(second->calls, fail ? 0u : 1u);
        if (fail) {
            ASSERT_TRUE(std::holds_alternative<EncodingFailed>(collected));
            plan.reset();
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
        } else {
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
            auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
            ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
            std::weak_ptr<const Callback> weak = first;
            first.reset();
            second.reset();
            plan.reset();
            EXPECT_FALSE(weak.expired());
            EXPECT_EQ(Collect(1).size(), 1u);
            EXPECT_TRUE(weak.expired());
        }
    }
}

TEST_P(CopyGraph, CustomImportedBufferMustSupportItsDeclaredKind)
{
    for (const auto kind : {FrameBufferBindingKind::UNIFORM, FrameBufferBindingKind::STORAGE}) {
        FrameGraphData data;
        data.buffers.push_back(
            {BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_SRC), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
        FrameCustomPass pass;
        pass.encoder    = std::make_shared<AnalysisCustomEncoder>();
        pass.sideEffect = true;
        pass.buffers.push_back({0, 0, {{1, 0}, 0, 16}, 0, FrameAccessMode::READ, kind});
        data.passes.emplace_back(std::move(pass));
        const auto lease    = Begin();
        const auto compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(1, std::move(data)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::INVALID_ARGUMENT);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    }
}

TEST_P(CopyGraph, InvalidDeclarationsFailBeforeAllocationEvenWithoutExports)
{
    for (const bool dynamicRendering : {true, false}) {
        if (GetParam() == API::DX12 && !dynamicRendering)
            continue;
        if (!dynamicRendering)
            ASSERT_TRUE(ResetDevice(false));
        const auto lease = Begin();
        for (bool compute : {false, true}) {
            FrameGraphBuilder builder;
            if (compute)
                ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Compute({})));
            else
                ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Custom({"native callback"})));
            auto compiled = context->Compile(lease, Freeze(builder));
            ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
            EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::COMPILE_FAILED);
        }
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    }
}

TEST_P(CopyGraph, SubmissionReleasesCpuGraphBeforeGpuRetirement)
{
    auto                                  graph    = SimpleGraph();
    std::weak_ptr<const FrozenFrameGraph> weak     = graph;
    const auto                            lease    = Begin();
    auto                                  compiled = context->Compile(lease, graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    graph.reset();
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    EXPECT_FALSE(weak.expired());
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    EXPECT_TRUE(weak.expired());
    EXPECT_EQ(Collect(1).size(), 1u);
}

TEST_P(CopyGraph, NamedCopiesProfileOnlyLiveWorkAndPreserveContents)
{
    for (bool dynamicRendering : {true, false}) {
        if (!dynamicRendering && GetParam() != API::VULKAN)
            continue;
        ASSERT_TRUE(ResetDevice(dynamicRendering));
        for (bool profiling : {false, true}) {
            context.reset();
            DeviceFrameContextInitInfo info;
            info.parallelNum  = 2;
            info.gpuProfiling = profiling;
            context.reset(device->CreateFrameContext(info));
            ASSERT_TRUE(context);
            auto upload       = BufferOf(MemoryType::CPU_TO_GPU, BufferUsageFlagBit::TRANSFER_SRC);
            auto deviceBuffer = BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_SRC | BufferUsageFlagBit::TRANSFER_DST);
            auto readback     = BufferOf(MemoryType::GPU_TO_CPU, BufferUsageFlagBit::TRANSFER_DST);
            ASSERT_TRUE(upload && deviceBuffer && readback);
            std::array<uint32_t, 16> expected;
            for (uint32_t i = 0; i < expected.size(); ++i)
                expected[i] = i * 17 + 3;
            auto *mapped = upload->Map();
            ASSERT_TRUE(mapped);
            std::memcpy(mapped, expected.data(), sizeof(expected));
            upload->UnMap();
            FrameGraphBuilder builder;
            const auto        src = Import(builder, upload, CopyBufferState::HOST_WRITE, true);
            const auto        mid = Import(builder, deviceBuffer, CopyBufferState::COMMON, false);
            const auto        dst = Import(builder, readback, CopyBufferState::HOST_READ, false);
            const auto unused     = Import(builder, BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_DST), CopyBufferState::COMMON, false);
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({src, mid, 0, 0, 64, false, "test.transfer"})));
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({mid, dst, 0, 0, 64})));
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({src, unused, 0, 0, 64, false, "test.dead"})));
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({dst, 0, 64})));
            const auto graph    = Freeze(builder);
            const auto lease    = Begin();
            auto       compiled = context->Compile(lease, graph);
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
            auto       plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
            const auto dispatched = context->Dispatch(plan);
            ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
            auto       collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
            const auto deadline  = std::chrono::steady_clock::now() + 5s;
            while (std::holds_alternative<FramePending>(collected) && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
                collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
            }
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
            auto recording = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
            ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recording)));
            const auto complete = Collect(1);
            ASSERT_EQ(complete.size(), 1u);
            ASSERT_EQ(complete[0].status, FrameCompletionStatus::COMPLETE);
            if (profiling) {
                const auto *profile = std::get_if<FrameGpuProfile>(&complete[0].gpuProfile);
                ASSERT_TRUE(profile);
                ASSERT_EQ(profile->intervals.size(), 1u);
                EXPECT_EQ(profile->intervals[0].label, "test.transfer");
                EXPECT_EQ(profile->intervals[0].pass, 0u);
                EXPECT_GE(profile->intervals[0].milliseconds, 0);
                EXPECT_LE(profile->intervals[0].milliseconds, profile->totalMilliseconds + .000001);
            } else
                EXPECT_TRUE(std::holds_alternative<std::monostate>(complete[0].gpuProfile));
            mapped = readback->Map();
            ASSERT_TRUE(mapped);
            EXPECT_EQ(std::memcmp(mapped, expected.data(), sizeof(expected)), 0);
            readback->UnMap();
        }
    }
}

TEST_P(CopyGraph, FrozenGraphSurvivesBuilderAndInputsAcrossTwoSlots)
{
    for (uint32_t round = 0; round < 3; ++round) {
        auto products = PreparePayload(round + 13);
        ASSERT_TRUE(products);
        std::weak_ptr<const PrepareProducts>     weak = products;
        std::array<BufferPtr, 2>                 readbacks;
        std::array<std::array<std::byte, 64>, 2> expected;
        for (uint32_t slot = 0; slot < 2; ++slot) {
            std::shared_ptr<const FrozenFrameGraph> graph;
            {
                FrameGraphBuilder builder;
                auto              upload  = BufferOf(MemoryType::CPU_ONLY, BufferUsageFlagBit::TRANSFER_SRC);
                auto              scratch = BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_SRC | BufferUsageFlagBit::TRANSFER_DST);
                auto              dead    = BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_DST);
                readbacks[slot] =
                    BufferOf(GetParam() == API::VULKAN ? MemoryType::CPU_ONLY : MemoryType::GPU_TO_CPU, BufferUsageFlagBit::TRANSFER_DST);
                ASSERT_TRUE(upload && scratch && dead && readbacks[slot]);
                const auto bytes = products->Read(products->records[slot]);
                ASSERT_EQ(bytes.size(), 64u);
                std::memcpy(expected[slot].data(), bytes.data(), 64);
                auto *mapped = upload->Map();
                ASSERT_TRUE(mapped);
                std::memcpy(mapped, bytes.data(), 64);
                upload->UnMap();
                auto src    = Import(builder, upload, CopyBufferState::HOST_WRITE, true);
                auto mid    = Import(builder, scratch, CopyBufferState::COMMON, false);
                auto dst    = Import(builder, readbacks[slot], CopyBufferState::HOST_READ, false);
                auto unused = Import(builder, dead, CopyBufferState::COMMON, false);
                EXPECT_EQ(Import(builder, upload, CopyBufferState::HOST_WRITE, true), src);
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({src, mid, 0, 0, 32})));
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({mid, dst, 0, 0, 32})));
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({src, mid, 32, 0, 32})));
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({mid, dst, 0, 32, 32})));
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({src, unused, 0, 0, 64})));
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({dst, 0, 64})));
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.KeepAlive(products)));
                graph = Freeze(builder);
                EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Copy({src, mid, 0, 0, 32})));
                EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Export({dst, 0, 64})));
                EXPECT_TRUE(
                    std::holds_alternative<FrameError>(builder.Import(upload, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true)));
                EXPECT_TRUE(std::holds_alternative<FrameError>(builder.KeepAlive({})));
                EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Freeze()));
            }
            ASSERT_TRUE(graph);
            const auto analysis = AnalyzeFrameGraph(*graph);
            ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analysis));
            EXPECT_EQ(std::get<FrameGraphAnalysis>(analysis).livePasses, (std::vector<uint32_t>{0, 1, 2, 3}));
            auto lease    = Begin();
            auto compiled = context->Compile(lease, graph);
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
            auto       plan     = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
            const auto identity = plan->GetIdentity();
            EXPECT_EQ(identity.graphId, graph->GetId());
            EXPECT_EQ(identity.lease, lease);
            EXPECT_TRUE(std::holds_alternative<FrameError>(context->DiscardUnsubmitted(lease)));
            EXPECT_TRUE(std::holds_alternative<FrameError>(context->Compile(lease, graph)));
            graph.reset();
            auto dispatched = context->Dispatch(plan);
            ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
            EXPECT_FALSE(plan);
            const auto ticket = std::get<EncodingTicket>(dispatched);
            auto       wrong  = ticket;
            ++wrong.sessionId;
            EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryCollect(wrong)));
            auto collected = context->TryCollect(ticket);
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
            auto recording = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
            EXPECT_EQ(recording->GetIdentity(), identity);
            EXPECT_TRUE(std::holds_alternative<FrameError>(context->TryCollect(ticket)));
            ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recording)));
        }
        products.reset();
        EXPECT_FALSE(weak.expired());
        EXPECT_TRUE(std::holds_alternative<FrameBusy>(context->TryBeginSlot()));
        const auto complete = Collect(2);
        ASSERT_EQ(complete.size(), 2u);
        for (const auto &item : complete)
            EXPECT_EQ(item.status, FrameCompletionStatus::COMPLETE);
        EXPECT_TRUE(weak.expired());
        for (size_t i = 0; i < readbacks.size(); ++i) {
            auto *mapped = readbacks[i]->Map();
            ASSERT_TRUE(mapped);
            EXPECT_EQ(std::memcmp(mapped, expected[i].data(), 64), 0);
            readbacks[i]->UnMap();
        }
    }
}

TEST_P(CopyGraph, RejectsUndefinedRangesOverflowAndForeignHandlesWithoutBorrowingSlot)
{
    for (uint32_t fault = 0; fault < 7; ++fault) {
        FrameGraphBuilder builder;
        auto              source =
            Import(builder, BufferOf(MemoryType::CPU_ONLY, fault == 5 ? BufferUsageFlagBit::TRANSFER_DST : BufferUsageFlagBit::TRANSFER_SRC),
                   CopyBufferState::HOST_WRITE, fault != 0);
        auto destination = Import(builder, BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_DST), CopyBufferState::COMMON, false);
        BufferCopyPass pass{source, destination, 0, 0, 64};
        if (fault == 1)
            pass.size = 32;
        if (fault == 2)
            pass.sourceOffset = UINT64_MAX;
        if (fault == 3)
            ++pass.source.graph;
        if (fault == 4)
            pass.destination = source;
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy(pass)));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({destination, 0, 64})));
        auto lease = Begin();
        auto graph = Freeze(builder);
        if (fault == 6) {
            auto data            = graph->GetData();
            data.buffers[0].size = 128;
            graph                = std::make_shared<const FrozenFrameGraph>(graph->GetId(), std::move(data));
        }
        auto compiled = context->Compile(lease, graph);
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        EXPECT_EQ(std::get<FrameError>(compiled).code, fault < 5 ? FrameErrorCode::COMPILE_FAILED : FrameErrorCode::INVALID_ARGUMENT);
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    }
}

TEST_P(CopyGraph, SideEffectKeepsPartialWritersButNotOverwrittenUndefinedProducer)
{
    FrameGraphBuilder builder;
    auto              upload = BufferOf(MemoryType::CPU_ONLY, BufferUsageFlagBit::TRANSFER_SRC);
    auto readback            = BufferOf(GetParam() == API::VULKAN ? MemoryType::CPU_ONLY : MemoryType::GPU_TO_CPU, BufferUsageFlagBit::TRANSFER_DST);
    ASSERT_TRUE(upload && readback);
    std::array<uint8_t, 64> expected;
    for (uint32_t i = 0; i < expected.size(); ++i)
        expected[i] = static_cast<uint8_t>(i * 3 + 1);
    auto *mapped = upload->Map();
    ASSERT_TRUE(mapped);
    std::memcpy(mapped, expected.data(), expected.size());
    upload->UnMap();
    auto undefined    = Import(builder, BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_SRC), CopyBufferState::COMMON, false);
    auto source       = Import(builder, upload, CopyBufferState::HOST_WRITE, true);
    auto intermediate = Import(builder, BufferOf(MemoryType::GPU_ONLY, BufferUsageFlagBit::TRANSFER_SRC | BufferUsageFlagBit::TRANSFER_DST),
                               CopyBufferState::COMMON, false);
    auto destination  = Import(builder, readback, CopyBufferState::HOST_READ, false);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({undefined, intermediate, 0, 0, 64})));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({source, intermediate, 0, 0, 32})));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({source, intermediate, 32, 32, 32})));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Copy({intermediate, destination, 0, 0, 64, true})));
    auto graph    = Freeze(builder);
    auto analysis = AnalyzeFrameGraph(*graph);
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analysis));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analysis).livePasses, (std::vector<uint32_t>{1, 2, 3}));
    auto compiled = context->Compile(Begin(), graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recording = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recording)));
    auto completed = Collect(1);
    ASSERT_EQ(completed.size(), 1u);
    ASSERT_EQ(completed[0].status, FrameCompletionStatus::COMPLETE);
    mapped = readback->Map();
    ASSERT_TRUE(mapped);
    EXPECT_EQ(std::memcmp(mapped, expected.data(), expected.size()), 0);
    readback->UnMap();
}

TEST_P(CopyGraph, ImportsAreNotRootsAndEmptyGraphNeverNeedsSubmission)
{
    auto lease = Begin();
    auto graph = SimpleGraph(false);
    ASSERT_TRUE(graph);
    auto result = context->Compile(lease, graph);
    EXPECT_TRUE(std::holds_alternative<FrameNoWork>(result));
    std::array<FrameCompletion, 1> completion;
    EXPECT_EQ(context->PollCompleted(completion), 0u);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->Compile(lease, graph)));
}

TEST_P(CopyGraph, CompiledPlanKeepsLeaseAndWrongContextCannotConsumeIt)
{
    auto lease  = Begin();
    auto graph  = SimpleGraph();
    auto result = context->Compile(lease, graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(result));
    auto                                plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(result));
    std::unique_ptr<DeviceFrameContext> other(device->CreateFrameContext({2, 1, 61}));
    ASSERT_TRUE(other);
    EXPECT_TRUE(std::holds_alternative<FrameError>(other->Dispatch(plan)));
    EXPECT_TRUE(plan);
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->DiscardUnsubmitted(lease)));
    plan.reset();
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->Compile(lease, graph)));
    auto next = Begin();
    result    = context->Compile(next, graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(result));
    std::get<std::unique_ptr<BackendCompiledFrame>>(result).reset();
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(next)));
}

TEST_P(CopyGraph, CancelDrainsSerialRecordingBeforeDiscard)
{
    auto                                  lease  = Begin();
    auto                                  graph  = SimpleGraph();
    std::weak_ptr<const FrozenFrameGraph> weak   = graph;
    auto                                  result = context->Compile(lease, graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(result));
    auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(result));
    graph.reset();
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    EXPECT_FALSE(weak.expired());
    const auto ticket = std::get<EncodingTicket>(dispatched);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->Cancel(ticket)));
    EXPECT_TRUE(weak.expired());
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->DiscardUnsubmitted(lease)));
    EXPECT_TRUE(std::holds_alternative<EncodingCancelled>(context->TryCollect(ticket)));
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    EXPECT_TRUE(Collect(0).empty());
}

TEST_P(CopyGraph, NativeBeginFailureProducesFailedEncodingWithoutSubmission)
{
    auto lease  = Begin();
    auto result = context->Compile(lease, SimpleGraph());
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(result));
    auto                  plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(result));
    std::function<void()> restoreFunction;
    Finally               restore{[&] { restoreFunction(); }};
    if (GetParam() == API::VULKAN) {
        auto      &fn           = const_cast<VulkanDeviceFunctions &>(static_cast<VulkanDevice *>(device)->GetDeviceFn());
        const auto saved        = fn.vkBeginCommandBuffer;
        restoreFunction         = [&fn, saved] { fn.vkBeginCommandBuffer = saved; };
        fn.vkBeginCommandBuffer = RejectGraphBegin;
    } else {
        auto      &fn    = const_cast<D3D12Functions &>(static_cast<D3D12Device *>(device)->GetFunctions());
        const auto saved = fn.resetList;
        restoreFunction  = [&fn, saved] { fn.resetList = saved; };
        fn.resetList     = [](ID3D12GraphicsCommandList *, ID3D12CommandAllocator *) -> HRESULT { return E_OUTOFMEMORY; };
    }
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    EXPECT_FALSE(plan);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->Cancel(std::get<EncodingTicket>(dispatched))));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<EncodingFailed>(collected));
    EXPECT_EQ(std::get<EncodingFailed>(collected).error.cause.nativeCode,
              GetParam() == API::VULKAN ? static_cast<int64_t>(VK_ERROR_OUT_OF_HOST_MEMORY) : static_cast<int64_t>(E_OUTOFMEMORY));
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    std::array<FrameCompletion, 1> completion;
    EXPECT_EQ(context->PollCompleted(completion), 0u);
}

TEST_P(CopyGraph, InvalidContextLimitsAndImageGraphAreRejected)
{
    DeviceFrameContextInitInfo info{1, 1, 62, 1};
    info.parallelNum = 0;
    std::unique_ptr<DeviceFrameContext> invalid(device->CreateFrameContext(info));
    EXPECT_FALSE(invalid);
    if (GetParam() == API::DX12) {
        FrameGraphData data;
        data.images.emplace_back();
        const auto lease  = Begin();
        auto       result = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(1, std::move(data)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(result));
        EXPECT_EQ(std::get<FrameError>(result).code, FrameErrorCode::COMPILE_FAILED);
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    }
}

INSTANTIATE_TEST_SUITE_P(WindowsBackends, CopyGraph, testing::Values(API::VULKAN, API::DX12));

