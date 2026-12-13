#include "AuroraTestHelper.h"
#include "ShaderArtifactTestHelper.h"

#include <array>
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/rdg/DirectFrameContext.h>
#include <aurora/rdg/FrameBindings.h>
#include <aurora/rdg/FrozenFrameGraph.h>
#include <aurora/rhi/Encoder.h>
#include <aurora/rhi/Shader.h>
#include <aurora/rhi/SubmitInfo.h>
#include <bit>
#include <chrono>
#include <core/archive/BinaryData.h>
#include <cstring>
#include <thread>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::test;

#if defined(SKY_PLATFORM_MACOS) || defined(SKY_PLATFORM_IOS)
    #include "rdg/MetalFrameCompiler.h"
    #include <MetalDevice.h>
namespace {
    constexpr uint32_t kSize    = 8;
    constexpr uint64_t kGraphId = 1;

    std::shared_ptr<const FrozenFrameGraph>
    BuildClearReadbackGraph(const ImagePtr &image, const Image::Descriptor &imageDesc, const BufferPtr &readback)
    {
        FrameGraphData data;

        FrameGraphBuffer buffer;
        buffer.buffer  = readback;
        buffer.size    = kSize * kSize * 4;
        buffer.initial = CopyBufferState::COMMON;
        buffer.final   = CopyBufferState::HOST_READ;
        data.buffers.push_back(buffer);

        FrameGraphImage target;
        target.image      = FrameImageReference(image);
        target.descriptor = imageDesc;
        target.initial    = ImageLayout::UNDEFINED;
        target.final      = ImageLayout::TRANSFER_SRC;
        data.images.push_back(target);

        FrameRasterPass clear;
        clear.color = GraphImageHandle{kGraphId, 0};
        clear.load  = LoadOp::CLEAR;
        clear.clear = ClearValue(0.25f, 0.5f, 0.75f, 1.0f);
        data.passes.push_back(clear);

        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraphId, 0};
        copy.image                  = GraphImageHandle{kGraphId, 0};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);

        data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, kSize * kSize * 4});
        return std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    }

    ShaderPtr MakeMetalFixtureShader(Device *device, const char *source, ShaderReflection reflection, bool graphics)
    {
        std::vector<ShaderBindingPolicy> policies;
        for (auto &resource : reflection.resources) {
            resource.declarationOwner = "rhi-test/metal-frame-context";
            if (resource.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC || resource.type == ShaderResourceType::STORAGE_BUFFER_DYNAMIC) {
                policies.push_back({resource.set, resource.binding, resource.type});
                resource.type = resource.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC ? ShaderResourceType::UNIFORM_BUFFER
                                                                                            : ShaderResourceType::STORAGE_BUFFER;
            }
        }
        reflection.declarations   = reflection.resources;
        reflection.declaredBlocks = reflection.blocks;
        auto makeFunction         = [&](ShaderStageFlagBit stage, const char *entry) {
            auto target = reflection;
            std::erase_if(target.resources, [&](const auto &resource) { return !resource.stages.TestBit(stage); });
            for (auto &resource : target.resources)
                resource.stages = stage;
            std::erase_if(target.blocks, [&](const auto &block) {
                return std::none_of(target.resources.begin(), target.resources.end(),
                                            [&](const auto &resource) { return resource.set == block.set && resource.binding == block.binding; });
            });
            std::erase_if(target.nativeBindings, [&](const auto &binding) { return binding.stage != stage; });
            const auto *bytes    = reinterpret_cast<const uint8_t *>(source);
            auto        artifact = MakeTestShaderArtifact(ShaderTarget::MSL, stage, {bytes, std::strlen(source)}, entry, std::move(target));
            if (!artifact)
                return ShaderFunctionPtr{};
            ShaderFunction::Descriptor descriptor{};
            descriptor.stage    = stage;
            descriptor.artifact = std::move(artifact);
            return ShaderFunctionPtr(device->CreateShaderFunction(descriptor));
        };
        auto first    = makeFunction(graphics ? ShaderStageFlagBit::VS : ShaderStageFlagBit::CS, graphics ? "VSMain" : "CSMain");
        auto fragment = graphics ? makeFunction(ShaderStageFlagBit::FS, "FSMain") : ShaderFunctionPtr{};
        if (!first || (graphics && !fragment))
            return {};
        ShaderReflection program;
        std::string      error;
        if (!MergeShaderReflections(first->GetArtifact()->reflection, program, error) ||
            (fragment && !MergeShaderReflections(fragment->GetArtifact()->reflection, program, error)))
            return {};
        for (const auto &policy : policies) {
            const auto found = std::find_if(program.resources.begin(), program.resources.end(),
                                            [&](const auto &resource) { return resource.set == policy.set && resource.binding == policy.binding; });
            if (found == program.resources.end())
                return {};
            found->type = policy.type;
        }
        Shader::Descriptor descriptor{};
        if (graphics) {
            descriptor.vs = first.Get();
            descriptor.ps = fragment.Get();
        } else
            descriptor.cs = first.Get();
        descriptor.reflection      = &program;
        descriptor.bindingPolicies = std::move(policies);
        return ShaderPtr(device->CreateShader(descriptor));
    }

    ShaderBlockLayout FixtureUniformBlock(uint32_t set, uint32_t binding, const char *name, bool vector)
    {
        ShaderBlockLayout block;
        block.name       = name;
        block.structName = vector ? "float4" : "Params";
        block.set        = set;
        block.binding    = binding;
        block.size       = vector ? 16 : 4;
        block.alignment  = vector ? 16 : 4;
        ShaderBlockMember member;
        member.name       = vector ? "color" : "value";
        member.size       = block.size;
        member.alignment  = block.alignment;
        member.scalarType = vector ? ShaderScalarType::FLOAT : ShaderScalarType::UINT;
        member.kind       = vector ? ShaderTypeKind::VECTOR : ShaderTypeKind::SCALAR;
        member.cols       = vector ? 4 : 1;
        block.members.push_back(member);
        return block;
    }

    ShaderPtr MakeFullscreenShader(Device *device, const char *fragmentSource = nullptr, const ShaderReflection *reflectionOverride = nullptr)
    {
        const char *source = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; };
vertex VOut VSMain(uint vid [[vertex_id]]) {
    const float2 positions[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    VOut out;
    out.position = float4(positions[vid], 0.0, 1.0);
    return out;
}
fragment float4 FSMain(VOut in [[stage_in]]) {
    return float4(0.0, 1.0, 0.0, 1.0);
}
)MSL";
        if (fragmentSource != nullptr)
            source = fragmentSource;

        return MakeMetalFixtureShader(device, source, reflectionOverride ? *reflectionOverride : ShaderReflection{}, true);
    }

    bool WaitForCompletion(DeviceFrameContext &context)
    {
        for (uint32_t i = 0; i < 2000; ++i) {
            std::array<FrameCompletion, 1> completion{};
            if (context.PollCompleted(completion) != 0)
                return completion[0].status == FrameCompletionStatus::COMPLETE;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
} // namespace

TEST_F(AuroraMetalTest, SamplerRejectsUnavailableAddressModes)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    for (const auto mode : {WrapMode::CLAMP_TO_BORDER, WrapMode::MIRROR_CLAMP_TO_EDGE}) {
        bool supported = false;
        if (mode == WrapMode::CLAMP_TO_BORDER) {
            if (__builtin_available(macOS 10.12, iOS 14.0, *))
                supported = true;
        } else if (__builtin_available(macOS 10.11, iOS 14.0, *))
            supported = true;
        Sampler::Descriptor desc;
        desc.addressModeU = mode;
        SamplerPtr sampler(device->CreateSampler(desc));
        if (!supported)
            EXPECT_FALSE(sampler);
        if (sampler)
            EXPECT_EQ(sampler->GetDevice(), device);
    }
    Sampler::Descriptor invalid;
    invalid.addressModeU = static_cast<WrapMode>(UINT32_MAX);
    SamplerPtr sampler(device->CreateSampler(invalid));
    EXPECT_FALSE(sampler);
}

TEST_F(AuroraMetalTest, QueueRejectsUnknownCommandsWithoutSubmittingFence)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    struct UnknownCommand final : CommandBuffer {
        void Begin() override
        {
        }
        void End() override
        {
        }
        void PipelineBarrier(const BarrierInfo &) override
        {
        }
        std::unique_ptr<GraphicsEncoder> CreateGraphicsEncoder() override
        {
            return {};
        }
        std::unique_ptr<ComputeEncoder> CreateComputeEncoder() override
        {
            return {};
        }
        std::unique_ptr<BlitEncoder> CreateBlitEncoder() override
        {
            return {};
        }
    } unknown;
    auto fence = MakeFence(device, true);
    ASSERT_TRUE(fence);
    EXPECT_EQ(fence->GetDevice(), device);
    ASSERT_TRUE(fence->TryReset().Succeeded());
    SubmitInfo submission;
    submission.commandBuffers = {&unknown};
    submission.fence          = fence.Get();
    auto *queue               = device->GetQueue(QueueType::GRAPHICS);
    EXPECT_EQ(queue->TrySubmit(submission).status, QueueSubmitStatus::REJECTED);
    EXPECT_EQ(fence->Query().status, FenceStatus::PENDING);
    std::unique_ptr<CommandPool> pool(device->CreateCommandPool(QueueType::GRAPHICS));
    ASSERT_TRUE(pool);
    auto *command = pool->Allocate();
    ASSERT_TRUE(command);
    command->Begin();
    command->End();
    submission.commandBuffers = {command, command};
    EXPECT_EQ(queue->TrySubmit(submission).status, QueueSubmitStatus::REJECTED);
    EXPECT_EQ(fence->Query().status, FenceStatus::PENDING);
    submission.commandBuffers = {command};
    EXPECT_TRUE(fence->TryReset().Succeeded());
    ASSERT_EQ(queue->TrySubmit(submission).status, QueueSubmitStatus::ACCEPTED);
    EXPECT_TRUE(fence->WaitFor(2'000'000'000));
    EXPECT_EQ(fence->Query().status, FenceStatus::SIGNALED);
    EXPECT_EQ(queue->TrySubmit(submission).status, QueueSubmitStatus::REJECTED);
}

TEST_F(AuroraMetalTest, RenderBarrierUsesAvailabilityAndRejectsBeforeSubmission)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    Image::Descriptor descriptor;
    descriptor.format = PixelFormat::RGBA8_UNORM;
    descriptor.extent = {kSize, kSize, 1};
    descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET;
    ImagePtr image(device->CreateImage(descriptor));
    ASSERT_TRUE(image);
    auto fence  = MakeFence(device);
    auto signal = MakeTimelineSema(device);
    ASSERT_TRUE(fence && signal);
    std::unique_ptr<CommandPool> pool(device->CreateCommandPool(QueueType::GRAPHICS));
    ASSERT_TRUE(pool);
    auto *command = pool->Allocate();
    ASSERT_TRUE(command);
    BarrierInfo barrier;
    barrier.srcStage = PipelineStageBit::FRAGMENT_SHADER;
    barrier.dstStage = PipelineStageBit::FRAGMENT_SHADER;
    barrier.memoryBarriers.push_back({AccessFlagBit::UAV, AccessFlagBit::SRV});
    SubmitInfo submission;
    submission.commandBuffers   = {command};
    submission.fence            = fence.Get();
    submission.signalSemaphores = {{signal.Get(), 7}};
    bool supported              = false;
    if (__builtin_available(macOS 10.14, iOS 16.0, *))
        supported = true;

    for (const bool deferred : {false, true}) {
        submission.signalSemaphores[0].value = deferred ? 8 : 7;
        ASSERT_TRUE(fence->TryReset().Succeeded());
        command->Begin();
        if (deferred)
            command->PipelineBarrier(barrier);
        {
            auto encoder = command->CreateGraphicsEncoder();
            ASSERT_TRUE(encoder);
            RenderingInfo info;
            info.renderArea        = {{0, 0}, {kSize, kSize}};
            info.numColors         = 1;
            info.colors[0].image   = image.Get();
            info.colors[0].loadOp  = LoadOp::CLEAR;
            info.colors[0].storeOp = StoreOp::STORE;
            encoder->BeginRendering(info);
            if (!deferred) {
                command->PipelineBarrier(barrier);
                command->PipelineBarrier(barrier);
            }
            encoder->EndRendering();
        }
        command->End();
        const auto result = device->GetQueue(QueueType::GRAPHICS)->TrySubmit(submission);
        if (supported) {
            ASSERT_EQ(result.status, QueueSubmitStatus::ACCEPTED);
            EXPECT_TRUE(fence->WaitFor(2'000'000'000));
            EXPECT_EQ(signal->GetCurrentValue(), submission.signalSemaphores[0].value);
        } else {
            EXPECT_EQ(result.status, QueueSubmitStatus::REJECTED);
            EXPECT_EQ(result.error.code, GpuErrorCode::UNSUPPORTED);
            EXPECT_EQ(fence->Query().status, FenceStatus::PENDING);
            EXPECT_EQ(signal->GetCurrentValue(), 0);
        }
    }
    command->Begin();
    command->End();
    submission.signalSemaphores[0].value = 9;
    ASSERT_TRUE(fence->TryReset().Succeeded());
    ASSERT_EQ(device->GetQueue(QueueType::GRAPHICS)->TrySubmit(submission).status, QueueSubmitStatus::ACCEPTED);
    EXPECT_TRUE(fence->WaitFor(2'000'000'000));
    EXPECT_EQ(signal->GetCurrentValue(), 9);
}

TEST_F(AuroraMetalTest, QueueWaitPrecedesAlreadyRecordedCopy)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    Buffer::Descriptor desc;
    desc.size   = 16;
    desc.memory = MemoryType::CPU_TO_GPU;
    desc.usage  = BufferUsageFlagBit::TRANSFER_SRC | BufferUsageFlagBit::TRANSFER_DST;
    BufferPtr source(device->CreateBuffer(desc)), target(device->CreateBuffer(desc));
    ASSERT_TRUE(source && target);
    auto *sourceBytes = source->Map();
    auto *targetBytes = target->Map();
    ASSERT_TRUE(sourceBytes && targetBytes);
    std::memset(sourceBytes, 0x5a, 16);
    std::memset(targetBytes, 0, 16);
    source->UnMap();
    target->UnMap();
    auto gate  = MakeTimelineSema(device);
    auto fence = MakeFence(device);
    ASSERT_TRUE(gate && fence);
    EXPECT_EQ(gate->GetDevice(), device);
    std::unique_ptr<CommandPool> pool(device->CreateCommandPool(QueueType::GRAPHICS));
    ASSERT_TRUE(pool);
    auto *command = pool->Allocate();
    ASSERT_TRUE(command);
    command->Begin();
    {
        auto copy = command->CreateBlitEncoder();
        copy->CopyBuffer(source.Get(), target.Get(), 16, 0, 0);
    }
    command->End();
    SubmitInfo submission;
    submission.commandBuffers = {command};
    submission.waitSemaphores = {{gate.Get(), 1, PipelineStageBit::TRANSFER}};
    submission.fence          = fence.Get();
    const auto submitted      = device->GetQueue(QueueType::GRAPHICS)->TrySubmit(submission);
    // Release the gate even after a failed check so test teardown cannot strand GPU work.
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto              beforeSignal = fence->Query();
    std::array<uint8_t, 16> before{};
    std::memcpy(before.data(), targetBytes, 16);
    gate->Signal(1);
    ASSERT_EQ(submitted.status, QueueSubmitStatus::ACCEPTED);
    EXPECT_EQ(beforeSignal.status, FenceStatus::PENDING);
    EXPECT_EQ(before, (std::array<uint8_t, 16>{}));
    ASSERT_TRUE(fence->WaitFor(2'000'000'000));
    for (uint32_t i = 0; i < 16; ++i)
        EXPECT_EQ(targetBytes[i], 0x5a);
}

TEST_F(AuroraMetalTest, FenceCannotBeRearmedAcrossQueuesWhileSubmitted)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    auto gate  = MakeTimelineSema(device);
    auto fence = MakeFence(device);
    ASSERT_TRUE(gate && fence);
    SubmitInfo first;
    first.waitSemaphores = {{gate.Get(), 1, PipelineStageBit::TOP}};
    first.fence          = fence.Get();
    const auto submitted = device->GetQueue(QueueType::GRAPHICS)->TrySubmit(first);
    SubmitInfo second;
    second.fence      = fence.Get();
    const auto reused = device->GetQueue(QueueType::TRANSFER)->TrySubmit(second);
    const auto reset  = fence->TryReset();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto beforeSignal = fence->Query();
    gate->Signal(1);
    ASSERT_EQ(submitted.status, QueueSubmitStatus::ACCEPTED);
    EXPECT_EQ(reused.status, QueueSubmitStatus::REJECTED);
    EXPECT_FALSE(reset.Succeeded());
    EXPECT_EQ(beforeSignal.status, FenceStatus::PENDING);
    ASSERT_TRUE(fence->WaitFor(2'000'000'000));
    ASSERT_EQ(device->GetQueue(QueueType::TRANSFER)->TrySubmit(second).status, QueueSubmitStatus::ACCEPTED);
    EXPECT_TRUE(fence->WaitFor(2'000'000'000));
}

TEST_F(AuroraMetalTest, FrameContextClearAndReadback)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    Image::Descriptor imageDesc;
    imageDesc.format      = PixelFormat::RGBA8_UNORM;
    imageDesc.extent      = {kSize, kSize, 1};
    imageDesc.mipLevels   = 1;
    imageDesc.arrayLayers = 1;
    imageDesc.samples     = SampleCount::X1;
    imageDesc.usage       = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    imageDesc.memory      = MemoryType::GPU_ONLY;
    ImagePtr image(device->CreateImage(imageDesc));
    ASSERT_NE(image, nullptr);

    Buffer::Descriptor bufferDesc;
    bufferDesc.size   = kSize * kSize * 4;
    bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(bufferDesc));
    ASSERT_NE(readback, nullptr);

    auto graph   = BuildClearReadbackGraph(image, imageDesc, readback);
    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);

    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto lease = std::get<DeviceFrameLease>(begun);

    auto compiled = context->Compile(lease, graph);
    if (auto *error = std::get_if<FrameError>(&compiled))
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));

    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    const auto ticket = std::get<EncodingTicket>(dispatched);

    auto collected = context->TryCollect(ticket);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));

    auto submitted = context->Submit(recorded);
    if (auto *rejected = std::get_if<SubmissionRejected>(&submitted))
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(submitted));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    for (uint32_t i = 0; i < kSize * kSize; ++i) {
        EXPECT_NE(pixels[i * 4 + 0], 0);
        EXPECT_NE(pixels[i * 4 + 1], 0);
        EXPECT_NE(pixels[i * 4 + 2], 0);
        EXPECT_EQ(pixels[i * 4 + 3], 255);
    }
    readback->UnMap();
}

TEST_F(AuroraMetalTest, RasterDynamicUniformOffsetsRemainDistinctAcrossDraws)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    const uint32_t     stride = std::max(256u, device->GetCapability().minUniformBufferOffsetAlignment);
    Buffer::Descriptor uniformDesc;
    uniformDesc.size   = uint64_t(stride) * 4;
    uniformDesc.usage  = BufferUsageFlagBit::UNIFORM;
    uniformDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr uniform(device->CreateBuffer(uniformDesc));
    ASSERT_TRUE(uniform);
    auto *mapped = uniform->Map();
    ASSERT_TRUE(mapped);
    std::memset(mapped, 0, uniformDesc.size);
    const std::array<float, 4> values[] = {{.2f, 0, 0, 0}, {0, .8f, 0, 0}, {.6f, .3f, 0, 0}};
    for (uint32_t i = 0; i < 3; ++i)
        std::memcpy(mapped + uint64_t(i + 1) * stride, values[i].data(), sizeof(values[i]));
    uniform->UnMap();
    ShaderReflection reflection;
    for (const uint32_t binding : {3u, 1u}) {
        ShaderResource resource;
        resource.type    = ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
        resource.name    = binding == 3 ? "a" : "b";
        resource.set     = 1;
        resource.binding = binding;
        resource.stages  = binding == 3 ? ShaderStageFlagBit::VS | ShaderStageFlagBit::FS : ShaderStageFlags(ShaderStageFlagBit::FS);
        reflection.resources.push_back(resource);
        reflection.blocks.push_back(FixtureUniformBlock(1, binding, resource.name.c_str(), true));
    }
    reflection.nativeBindings = {{1, 3, ShaderStageFlagBit::VS, 2, ShaderNativeCategory::METAL_BUFFER},
                                 {1, 3, ShaderStageFlagBit::FS, 5, ShaderNativeCategory::METAL_BUFFER},
                                 {1, 1, ShaderStageFlagBit::FS, 9, ShaderNativeCategory::METAL_BUFFER}};
    auto shader               = MakeFullscreenShader(device, R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; float red; };
vertex VOut VSMain(uint id [[vertex_id]], constant float4 &a [[buffer(2)]]) {
    const float2 positions[3] = {float2(-1, -1), float2(3, -1), float2(-1, 3)};
    VOut result; result.position = float4(positions[id], 0, 1); result.red = a.r; return result;
}
fragment float4 FSMain(VOut input [[stage_in]], constant float4 &a [[buffer(5)]], constant float4 &b [[buffer(9)]]) {
    return float4(input.red, b.g, a.r, 1);
}
)MSL",
                                                     &reflection);
    ASSERT_TRUE(shader);
    Image::Descriptor imageDesc;
    imageDesc.format = PixelFormat::RGBA8_UNORM;
    imageDesc.extent = {kSize, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    ImagePtr image(device->CreateImage(imageDesc));
    ASSERT_TRUE(image);
    Buffer::Descriptor readbackDesc;
    readbackDesc.size   = kSize * kSize * 4;
    readbackDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    readbackDesc.memory = MemoryType::GPU_TO_CPU;
    BufferPtr readback(device->CreateBuffer(readbackDesc));
    ASSERT_TRUE(readback);
    auto             data = BuildClearReadbackGraph(image, imageDesc, readback)->GetData();
    FrameGraphBuffer constants;
    constants.buffer      = uniform;
    constants.size        = uniformDesc.size;
    constants.initial     = CopyBufferState::HOST_WRITE;
    constants.final       = CopyBufferState::SHADER_READ;
    constants.initialized = true;
    data.buffers.push_back(constants);
    FrameRasterPass pass;
    pass.color = {kGraphId, 0};
    pass.load  = LoadOp::LOAD;
    for (uint32_t i = 0; i < 2; ++i) {
        RasterDraw draw;
        draw.shader              = shader;
        draw.command.vertexCount = 3;
        draw.scissor             = {{static_cast<int32_t>(i * 4), 0}, {4, kSize}};
        RasterBindingDraft bindings;
        bindings.uniforms.push_back({1, 3, {{kGraphId, 1}, 0, 16}, (i ? 3u : 1u) * stride});
        bindings.uniforms.push_back({1, 1, {{kGraphId, 1}, 0, 16}, (i ? 3u : 2u) * stride});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
        pass.draws.push_back(std::move(draw));
    }
    data.passes.insert(data.passes.begin() + 1, std::move(pass));
    auto                                graph = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    const auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto       plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    const auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));
    auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    const std::array<int, 3> expected[] = {{51, 204, 51}, {153, 77, 153}};
    for (uint32_t i = 0; i < 2; ++i)
        for (uint32_t channel = 0; channel < 3; ++channel)
            EXPECT_NEAR(pixels[(4 * kSize + 2 + i * 4) * 4 + channel], expected[i][channel], 2);
    readback->UnMap();
}

TEST_F(AuroraMetalTest, FrameContextDrawsFullscreenTriangle)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    Image::Descriptor imageDesc;
    imageDesc.format      = PixelFormat::RGBA8_UNORM;
    imageDesc.extent      = {kSize, kSize, 1};
    imageDesc.mipLevels   = 1;
    imageDesc.arrayLayers = 1;
    imageDesc.samples     = SampleCount::X1;
    imageDesc.usage       = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    imageDesc.memory      = MemoryType::GPU_ONLY;
    ImagePtr image(device->CreateImage(imageDesc));
    ASSERT_NE(image, nullptr);

    Buffer::Descriptor bufferDesc;
    bufferDesc.size   = kSize * kSize * 4;
    bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(bufferDesc));
    ASSERT_NE(readback, nullptr);

    FrameGraphData   data;
    FrameGraphBuffer buffer;
    buffer.buffer  = readback;
    buffer.size    = bufferDesc.size;
    buffer.initial = CopyBufferState::COMMON;
    buffer.final   = CopyBufferState::HOST_READ;
    data.buffers.push_back(buffer);

    FrameGraphImage target;
    target.image      = FrameImageReference(image);
    target.descriptor = imageDesc;
    target.initial    = ImageLayout::UNDEFINED;
    target.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(target);

    FrameRasterPass raster;
    raster.color = GraphImageHandle{kGraphId, 0};
    raster.load  = LoadOp::CLEAR;
    raster.clear = ClearValue(0.25f, 0.5f, 0.75f, 1.0f);
    raster.draws.push_back({MakeFullscreenShader(device), {}, {3, 1, 0, 0}, {}});
    data.passes.push_back(raster);

    BufferImageCopyPass copy;
    copy.buffer                 = GraphBufferHandle{kGraphId, 0};
    copy.image                  = GraphImageHandle{kGraphId, 0};
    copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.imageExtent     = {kSize, kSize, 1};
    copy.region.subRange.layers = 1;
    data.passes.push_back(copy);
    data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, bufferDesc.size});

    auto graph   = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));

    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    if (auto *error = std::get_if<FrameError>(&compiled))
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));

    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded  = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    auto submitted = context->Submit(recorded);
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(submitted));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    for (uint32_t i = 0; i < kSize * kSize; ++i) {
        EXPECT_EQ(pixels[i * 4 + 0], 0);
        EXPECT_EQ(pixels[i * 4 + 1], 255);
        EXPECT_EQ(pixels[i * 4 + 2], 0);
        EXPECT_EQ(pixels[i * 4 + 3], 255);
    }
    readback->UnMap();
}

namespace {
    ShaderFunctionPtr MetalConstantFunction(Device *device, const char *source, ShaderStageFlagBit stage,
                                            std::vector<ShaderVariantBinding> bindings = {})
    {
        ShaderFunction::Descriptor desc{};
        desc.stage        = stage;
        const auto *bytes = reinterpret_cast<const uint8_t *>(source);
        const auto base = MakeTestShaderArtifact(ShaderTarget::MSL, stage, {bytes, std::strlen(source)}, stage == ShaderStageFlagBit::VS ? "VSMain" : "FSMain");
        if (!base)
            return {};
        auto artifact = *base;
        if (bindings.empty()) {
            if (stage == ShaderStageFlagBit::VS)
                bindings = {{"FLIP", "flip", ShaderVariantType::BOOL, ShaderVariantLowering::NATIVE, 1, 0}};
            else
                bindings = {{"SIGNED", "signedValue", ShaderVariantType::INT32, ShaderVariantLowering::NATIVE, 0, 1},
                            {"ENABLED", "enabled", ShaderVariantType::BOOL, ShaderVariantLowering::NATIVE, 1, 0},
                            {"UNSIGNED", "unsignedValue", ShaderVariantType::UINT32, ShaderVariantLowering::NATIVE, 2, 2},
                            {"MULTIPLIER", "multiplier", ShaderVariantType::UINT32, ShaderVariantLowering::NATIVE, 3, 5}};
        }
        artifact.variantBindings = std::move(bindings);
        std::string error;
        if (!SealShaderArtifact(artifact, error))
            return {};
        desc.artifact = std::make_shared<const ShaderStageArtifact>(std::move(artifact));
        return ShaderFunctionPtr(device->CreateShaderFunction(desc));
    }
    ShaderPtr MetalConstantProgram(Device                     *device,
                                   const ShaderFunctionPtr    &vertex,
                                   const ShaderFunctionPtr    &fragment,
                                   const ShaderSpecialization *values = nullptr)
    {
        if (!vertex || !fragment)
            return {};
        ShaderReflection reflection;
        std::string      error;
        if (!MergeShaderReflections(vertex->GetArtifact()->reflection, reflection, error) ||
            !MergeShaderReflections(fragment->GetArtifact()->reflection, reflection, error))
            return {};
        Shader::Descriptor desc{};
        desc.vs             = vertex.Get();
        desc.ps             = fragment.Get();
        desc.reflection     = &reflection;
        desc.specialization = values;
        return ShaderPtr(device->CreateShader(desc));
    }
    constexpr const char *MetalConstantVertex   = R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        constant bool flip [[function_constant(1)]];
        struct Vertex { float4 position [[position]]; };
        vertex Vertex VSMain(uint id [[vertex_id]]) {
            const float2 positions[3] = {float2(-1,-1), float2(3,-1), float2(-1,3)};
            Vertex v;
            v.position = float4(positions[id], 0, 1);
            if (is_function_constant_defined(flip) && flip)
                v.position.y = -v.position.y;
            return v;
        }
    )MSL";
    constexpr const char *MetalConstantFragment = R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        constant int signedValue [[function_constant(0)]];
        constant bool enabled [[function_constant(1)]];
        constant uint unsignedValue [[function_constant(2)]];
        constant uint multiplier [[function_constant(3)]];
        fragment float4 FSMain() {
            const int i = is_function_constant_defined(signedValue) ? signedValue : 1;
            const bool b = is_function_constant_defined(enabled) ? enabled : false;
            const uint u = is_function_constant_defined(unsignedValue) ? unsignedValue : 2;
            const float f = is_function_constant_defined(multiplier) ? float(multiplier) * 0.1f : 0.5f;
            return float4(float(i) * 0.1f, b ? 0.8f : 0.2f, float(u) * f * 0.1f, 1);
        }
    )MSL";
} // namespace

TEST_F(AuroraMetalTest, SpecializationValuesProducePrivateFunctionsAndPreserveSharedDefaults)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    const auto vertex   = MetalConstantFunction(device, MetalConstantVertex, ShaderStageFlagBit::VS);
    const auto fragment = MetalConstantFunction(device, MetalConstantFragment, ShaderStageFlagBit::FS);
    ASSERT_TRUE(vertex && fragment);
    ShaderSpecialization first, second;
    first.entries = {{0, 3, ShaderStageFlagBit::FS, ShaderVariantType::INT32, "SIGNED"},
                     {1, 1, ShaderStageFlagBit::FS, ShaderVariantType::BOOL, "ENABLED"},
                     {2, 4, ShaderStageFlagBit::FS, ShaderVariantType::UINT32, "UNSIGNED"},
                     {3, 5, ShaderStageFlagBit::FS, ShaderVariantType::UINT32, "MULTIPLIER"}};
    second.entries = {{0, 7, ShaderStageFlagBit::FS, ShaderVariantType::INT32, "SIGNED"},
                      {1, 0, ShaderStageFlagBit::FS, ShaderVariantType::BOOL, "ENABLED"},
                      {2, 2, ShaderStageFlagBit::FS, ShaderVariantType::UINT32, "UNSIGNED"},
                      {3, 10, ShaderStageFlagBit::FS, ShaderVariantType::UINT32, "MULTIPLIER"}};
    const std::array shaders{MetalConstantProgram(device, vertex, fragment), MetalConstantProgram(device, vertex, fragment, &first),
                             MetalConstantProgram(device, vertex, fragment, &second), MetalConstantProgram(device, vertex, fragment)};
    for (const auto &shader : shaders)
        ASSERT_TRUE(shader);
    Image::Descriptor imageDesc;
    imageDesc.format = PixelFormat::RGBA8_UNORM;
    imageDesc.extent = {kSize * 4, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    ImagePtr image(device->CreateImage(imageDesc));
    ASSERT_TRUE(image);
    Buffer::Descriptor bufferDesc;
    bufferDesc.size   = uint64_t(imageDesc.extent.width) * imageDesc.extent.height * 4;
    bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(bufferDesc));
    ASSERT_TRUE(readback);
    FrameGraphData data;
    data.buffers.push_back({readback, bufferDesc.size, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    FrameGraphImage target;
    target.image      = FrameImageReference(image);
    target.descriptor = imageDesc;
    target.initial    = ImageLayout::UNDEFINED;
    target.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(target);
    FrameRasterPass pass;
    pass.color = {kGraphId, 0};
    for (uint32_t index = 0; index < shaders.size(); ++index) {
        RasterDraw draw;
        draw.shader              = shaders[index];
        draw.command.vertexCount = 3;
        draw.scissor             = {{static_cast<int32_t>(index * kSize), 0}, {kSize, kSize}};
        pass.draws.push_back(std::move(draw));
    }
    data.passes.emplace_back(std::move(pass));
    BufferImageCopyPass copy;
    copy.buffer                 = {kGraphId, 0};
    copy.image                  = {kGraphId, 0};
    copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.imageExtent     = imageDesc.extent;
    copy.region.subRange.layers = 1;
    data.passes.emplace_back(copy);
    data.exports.push_back({{kGraphId, 0}, 0, bufferDesc.size});
    const auto                          graph = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    const auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto       plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    const auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));
    const auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    const std::array colors{std::array{25.5f, 51.f, 25.5f}, std::array{76.5f, 204.f, 51.f}, std::array{178.5f, 51.f, 51.f},
                            std::array{25.5f, 51.f, 25.5f}};
    for (uint32_t index = 0; index < colors.size(); ++index) {
        const auto offset = (kSize / 2 * imageDesc.extent.width + index * kSize + kSize / 2) * 4;
        for (uint32_t channel = 0; channel < 3; ++channel)
            EXPECT_NEAR(pixels[offset + channel], colors[index][channel], 1) << "shader " << index << " channel " << channel;
        EXPECT_EQ(pixels[offset + 3], 255u);
    }
    readback->UnMap();
}

TEST_F(AuroraMetalTest, SpecializationRejectsInvalidValuesAndAllowsIndependentStageTypes)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    const auto vertex   = MetalConstantFunction(device, MetalConstantVertex, ShaderStageFlagBit::VS);
    const auto fragment = MetalConstantFunction(device, MetalConstantFragment, ShaderStageFlagBit::FS);
    ASSERT_TRUE(vertex && fragment);
    for (const auto &entries : {std::vector<ShaderSpecializationEntry>{{99, 1}}, std::vector<ShaderSpecializationEntry>{{0, 1, ShaderStageFlagBit::FS, ShaderVariantType::INT32, "SIGNED"}, {0, 2, ShaderStageFlagBit::FS, ShaderVariantType::INT32, "SIGNED"}},
                                std::vector<ShaderSpecializationEntry>{{1, 2, ShaderStageFlagBit::FS, ShaderVariantType::BOOL, "ENABLED"}}}) {
        const ShaderSpecialization values{entries};
        EXPECT_FALSE(MetalConstantProgram(device, vertex, fragment, &values));
    }
    const auto conflicting = MetalConstantFunction(device, R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        constant uint enabled [[function_constant(1)]];
        fragment float4 FSMain() {
            const uint value = is_function_constant_defined(enabled) ? enabled : 1;
            return float4(float(value), 0, 0, 1);
        }
    )MSL",
                                                   ShaderStageFlagBit::FS, {{"ENABLED", "enabled", ShaderVariantType::UINT32, ShaderVariantLowering::NATIVE, 1, 1}});
    ASSERT_TRUE(conflicting);
    const ShaderSpecialization conflict{{{1, 1, ShaderStageFlagBit::VS, ShaderVariantType::BOOL, "FLIP"},
                                         {1, 2, ShaderStageFlagBit::FS, ShaderVariantType::UINT32, "ENABLED"}}};
    EXPECT_TRUE(MetalConstantProgram(device, vertex, conflicting, &conflict));
    const auto unsupported = MetalConstantFunction(device, R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        constant half halfValue [[function_constant(8)]];
        fragment float4 FSMain() {
            const half value = is_function_constant_defined(halfValue) ? halfValue : half(1);
            return float4(float(value), 0, 0, 1);
        }
    )MSL",
                                                   ShaderStageFlagBit::FS,
                                                   {{"HALF", "halfValue", ShaderVariantType::UINT32, ShaderVariantLowering::NATIVE, 8, 1}});
    ASSERT_TRUE(unsupported);
    const ShaderSpecialization halfValue{{{8, 1, ShaderStageFlagBit::FS, ShaderVariantType::UINT32, "HALF"}}};
    EXPECT_FALSE(MetalConstantProgram(device, vertex, unsupported, &halfValue));
}

TEST_F(AuroraMetalTest, GraphicsPipelinesReuseAcrossFramesAndRemainPinnedAfterCacheClear)
{
    auto *device = static_cast<MetalDevice *>(GetDevice());
    ASSERT_TRUE(device);
    const auto shader = MakeFullscreenShader(device);
    ASSERT_TRUE(shader);
    Image::Descriptor descriptor;
    descriptor.format = PixelFormat::RGBA8_UNORM;
    descriptor.extent = {kSize, kSize, 1};
    descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    const ImagePtr  image(device->CreateImage(descriptor));
    const BufferPtr readback(device->CreateBuffer({kSize * kSize * 4, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(image && readback);
    auto       data = BuildClearReadbackGraph(image, descriptor, readback)->GetData();
    RasterDraw draw;
    draw.shader              = shader;
    draw.command.vertexCount = 3;
    std::get<FrameRasterPass>(data.passes[0]).draws.push_back(draw);
    const auto                          graph = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    CounterPtr<GraphicsPipeline> previous;
    for (uint32_t round = 0; round < 3; ++round) {
        const auto begun = context->TryBeginSlot();
        ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
        auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto        plan     = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        const auto &native   = static_cast<const MetalCompiledFrame &>(*plan);
        const auto &pipeline = std::get<MetalRasterStep>(native.encoder->steps[0]).draws[0].pipeline;
        if (round == 1) {
            EXPECT_EQ(pipeline.Get(), previous.Get());
            device->GetFramePipelineCache().Clear();
            previous.Reset(nullptr);
            EXPECT_EQ(pipeline->GetRef(), 1u);
        } else if (!round) {
            previous = pipeline;
        }
        const auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
        ASSERT_TRUE(WaitForCompletion(*context));
    }
    const auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels[(4 * kSize + 4) * 4 + 1], 255u);
    readback->UnMap();
}

TEST_F(AuroraMetalTest, FrameContextDirectAndIndirectComputeUseDynamicOffsetsInBindingOrder)
{
    auto *device = static_cast<MetalDevice *>(GetDevice());
    ASSERT_TRUE(device);
    for (const bool indirect : {false, true}) {
        SCOPED_TRACE(indirect ? "indirect" : "direct");
        const char      *source = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct Params { uint value; };
kernel void CSMain(constant Params &first [[buffer(0)]], constant Params &second [[buffer(1)]],
                   device uint *output [[buffer(2)]], uint id [[thread_position_in_grid]]) {
    output[id] = first.value + 10 * second.value + id;
}
)MSL";
        ShaderReflection reflection;
        for (const auto binding : {1u, 3u}) {
            ShaderResource uniform;
            uniform.type    = ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
            uniform.name    = binding == 1 ? "first" : "second";
            uniform.binding = binding;
            uniform.stages  = ShaderStageFlagBit::CS;
            reflection.resources.push_back(uniform);
            reflection.blocks.push_back(FixtureUniformBlock(0, binding, uniform.name.c_str(), false));
            reflection.nativeBindings.push_back({0, binding, ShaderStageFlagBit::CS, binding == 1 ? 0u : 1u, ShaderNativeCategory::METAL_BUFFER});
        }
        ShaderResource storage;
        storage.name          = "output";
        storage.type          = ShaderResourceType::STORAGE_BUFFER;
        storage.set           = 1;
        storage.access        = ShaderResourceAccess::READ_WRITE;
        storage.bufferKind    = ShaderBufferKind::STRUCTURED;
        storage.elementStride = 4;
        storage.stages        = ShaderStageFlagBit::CS;
        reflection.resources.push_back(storage);
        reflection.nativeBindings.push_back({1, 0, ShaderStageFlagBit::CS, 2, ShaderNativeCategory::METAL_BUFFER});
        reflection.threadGroupSize[0] = reflection.threadGroupSize[1] = reflection.threadGroupSize[2] = 1;
        auto shader = MakeMetalFixtureShader(device, source, reflection, false);
        ASSERT_TRUE(shader);
        Buffer::Descriptor bufferDesc;
        bufferDesc.size   = 1024;
        bufferDesc.usage  = BufferUsageFlagBit::UNIFORM;
        bufferDesc.memory = MemoryType::CPU_TO_GPU;
        auto input        = BufferPtr(device->CreateBuffer(bufferDesc));
        ASSERT_TRUE(input);
        std::array<uint32_t, 256> values{};
        values[64]   = 11;
        values[128]  = 7;
        auto *mapped = input->Map();
        ASSERT_TRUE(mapped);
        std::memcpy(mapped, values.data(), sizeof(values));
        input->UnMap();
        bufferDesc.size   = 16;
        bufferDesc.usage  = BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_SRC;
        bufferDesc.memory = MemoryType::GPU_ONLY;
        auto output       = BufferPtr(device->CreateBuffer(bufferDesc));
        ASSERT_TRUE(output);
        bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
        bufferDesc.memory = MemoryType::CPU_TO_GPU;
        auto readback     = BufferPtr(device->CreateBuffer(bufferDesc));
        ASSERT_TRUE(readback);
        FrameGraphData data;
        data.buffers.push_back({input, 1024, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true});
        data.buffers.push_back({output, 16, CopyBufferState::COMMON, CopyBufferState::COMMON, false});
        data.buffers.push_back({readback, 16, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
        FrameComputePass compute;
        compute.shader   = std::move(shader);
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
            data.buffers.push_back({upload, sizeof(dispatch), CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true});
            data.buffers.push_back({argumentBuffer, sizeof(dispatch), CopyBufferState::COMMON, CopyBufferState::COMMON, false});
            data.passes.emplace_back(BufferCopyPass{{kGraphId, 3}, {kGraphId, 4}, 0, 0, sizeof(dispatch)});
            compute.dispatch = ComputeIndirectDispatch{{{kGraphId, 4}, 0, sizeof(dispatch)}};
        }
        ComputeBindingDraft bindings;
        bindings.buffers.push_back({0, 3, {{kGraphId, 0}, 0, 16}, 512, FrameAccessMode::READ});
        bindings.buffers.push_back({0, 1, {{kGraphId, 0}, 0, 16}, 256, FrameAccessMode::READ});
        bindings.buffers.push_back({1, 0, {{kGraphId, 1}, 0, 16}, 0, FrameAccessMode::WRITE});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(compute, std::move(bindings))));
        compute.sideEffect = true;
        data.passes.emplace_back(compute);
        data.passes.emplace_back(std::move(compute));
        data.passes.emplace_back(BufferCopyPass{{kGraphId, 1}, {kGraphId, 2}, 0, 0, 16});
        data.exports.push_back({{kGraphId, 2}, 0, 16});
        const auto                          graph = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
        std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
        ASSERT_TRUE(context);
        CounterPtr<ComputePipeline> previousPipeline;
        CounterPtr<ResourceGroup>   previousGroup;
        for (uint32_t round = 0; round < 2; ++round) {
            const auto begun = context->TryBeginSlot();
            ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
            auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
            auto        plan   = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
            const auto &native = static_cast<const MetalCompiledFrame &>(*plan);
            const auto &first  = std::get<MetalComputeStep>(native.encoder->steps[indirect ? 1 : 0]);
            const auto &second = std::get<MetalComputeStep>(native.encoder->steps[indirect ? 2 : 1]);
            ASSERT_EQ(first.sets.size(), 2u);
            ASSERT_EQ(second.sets.size(), 2u);
            EXPECT_EQ(first.pipeline.Get(), second.pipeline.Get());
            EXPECT_EQ(first.sets[0].group.Get(), second.sets[0].group.Get());
            EXPECT_EQ(first.sets[1].group.Get(), second.sets[1].group.Get());
            if (round) {
                EXPECT_EQ(first.pipeline.Get(), previousPipeline.Get());
                EXPECT_NE(first.sets[0].group.Get(), previousGroup.Get());
                device->GetFrameComputePipelineCache().Clear();
                previousPipeline.Reset(nullptr);
                previousGroup.Reset(nullptr);
                EXPECT_EQ(first.pipeline->GetRef(), 2u);
            } else {
                previousPipeline = first.pipeline;
                previousGroup    = first.sets[0].group;
            }
            auto dispatched = context->Dispatch(plan);
            ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
            auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
            auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
            ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
            ASSERT_TRUE(WaitForCompletion(*context));
        }
        const auto *result = reinterpret_cast<const uint32_t *>(readback->Map());
        ASSERT_TRUE(result);
        for (uint32_t i = 0; i < 4; ++i)
            EXPECT_EQ(result[i], 81u + i);
        readback->UnMap();
    }
}

TEST_F(AuroraMetalTest, FrameContextRejectsInvalidComputeDeclarations)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    FrameGraphData data;
    data.passes.push_back(FrameComputePass{});
    auto graph = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));

    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
    EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::COMPILE_FAILED);
}

TEST_F(AuroraMetalTest, CustomFailureCanBeDiscardedBeforeSlotReuse)
{
    class Callback final : public FrameCustomPassEncoder {
    public:
        mutable uint32_t     calls = 0;
        FrameOperationResult Encode(FrameCustomPassContext &context) const noexcept override
        {
            ++calls;
            auto encoder = context.command.CreateComputeEncoder();
            return FrameError{FrameErrorCode::ENCODE_FAILED, "Custom failed after creating an encoder"};
        }
    };
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    Buffer::Descriptor bufferDesc;
    bufferDesc.size  = kSize * kSize * 4;
    bufferDesc.usage = BufferUsageFlagBit::STORAGE;
    auto buffer      = BufferPtr(device->CreateBuffer(bufferDesc));
    ASSERT_TRUE(buffer);
    auto           first  = std::make_shared<Callback>();
    auto           second = std::make_shared<Callback>();
    FrameGraphData data;
    data.buffers.push_back({buffer, bufferDesc.size, CopyBufferState::COMMON, CopyBufferState::COMMON, false});
    for (const auto &callback : {first, second}) {
        FrameCustomPass pass;
        pass.encoder = callback;
        pass.buffers.push_back({0, 0, {{kGraphId, 0}, 0, bufferDesc.size}, 0, FrameAccessMode::WRITE, FrameBufferBindingKind::STORAGE});
        pass.sideEffect = true;
        data.passes.emplace_back(std::move(pass));
    }
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto lease    = std::get<DeviceFrameLease>(begun);
    auto       compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    EXPECT_FALSE(plan);
    const auto result = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<EncodingFailed>(result));
    EXPECT_EQ(std::get<EncodingFailed>(result).error.code, FrameErrorCode::ENCODE_FAILED);
    EXPECT_EQ(first->calls, 1u);
    EXPECT_EQ(second->calls, 0u);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    Image::Descriptor imageDesc;
    imageDesc.format = PixelFormat::RGBA8_UNORM;
    imageDesc.extent = {kSize, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    const auto image = ImagePtr(device->CreateImage(imageDesc));
    ASSERT_TRUE(image);
    bufferDesc.usage    = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory   = MemoryType::CPU_TO_GPU;
    const auto readback = BufferPtr(device->CreateBuffer(bufferDesc));
    ASSERT_TRUE(readback);
    begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    compiled = context->Compile(std::get<DeviceFrameLease>(begun), BuildClearReadbackGraph(image, imageDesc, readback));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    plan.reset();
    ASSERT_TRUE(WaitForCompletion(*context));
    const auto *pixels = readback->Map();
    ASSERT_TRUE(pixels);
    EXPECT_NEAR(pixels[0], 64, 1);
    EXPECT_NEAR(pixels[1], 128, 1);
    readback->UnMap();
}

TEST_F(AuroraMetalTest, FrameContextRejectsForeignAndForgedPlansBeforeConsumingIssuedPlan)
{
    class Callback final : public FrameCustomPassEncoder {
    public:
        mutable uint32_t     calls = 0;
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            ++calls;
            return FrameOperationComplete{};
        }
    };
    class UnknownPlan final : public BackendCompiledFrame {
    public:
        CompiledFrameIdentity identity;
        CompiledFrameIdentity GetIdentity() const noexcept override
        {
            return identity;
        }
    };
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    std::unique_ptr<DeviceFrameContext> first(device->CreateFrameContext({1, 1, 1}));
    std::unique_ptr<DeviceFrameContext> second(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(first && second);
    const auto      callback = std::make_shared<Callback>();
    FrameGraphData  data;
    FrameCustomPass pass;
    pass.encoder    = callback;
    pass.sideEffect = true;
    data.passes.emplace_back(std::move(pass));
    const auto begun = first->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto lease    = std::get<DeviceFrameLease>(begun);
    auto       compiled = first->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan                                      = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto forged                                    = std::make_unique<UnknownPlan>();
    forged->identity                               = plan->GetIdentity();
    std::unique_ptr<BackendCompiledFrame> unknown  = std::move(forged);
    const auto                            rejected = first->Dispatch(unknown);
    ASSERT_TRUE(std::holds_alternative<FrameError>(rejected));
    EXPECT_EQ(std::get<FrameError>(rejected).code, FrameErrorCode::WRONG_CONTEXT);
    EXPECT_TRUE(unknown);
    EXPECT_TRUE(std::holds_alternative<FrameError>(second->Dispatch(plan)));
    EXPECT_TRUE(plan);
    EXPECT_EQ(callback->calls, 0u);
    const auto dispatched = first->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    EXPECT_FALSE(plan);
    EXPECT_TRUE(std::holds_alternative<FrameError>(first->Dispatch(plan)));
    auto collected = first->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    EXPECT_EQ(callback->calls, 1u);
    std::get<std::unique_ptr<RecordedFrame>>(collected).reset();
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(first->DiscardUnsubmitted(lease)));
}

TEST_F(AuroraMetalTest, NativeRecordingFailureCannotPublishReceiptAndReleasesConsumedPlan)
{
    class Callback final : public FrameCustomPassEncoder {
    public:
        mutable uint32_t     calls = 0;
        FrameOperationResult Encode(FrameCustomPassContext &context) const noexcept override
        {
            ++calls;
            Image         unknownOwner;
            RenderingInfo info;
            info.numColors       = 1;
            info.colors[0].image = &unknownOwner;
            auto encoder         = context.command.CreateGraphicsEncoder();
            encoder->BeginRendering(info);
            return FrameOperationComplete{};
        }
    };
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    const auto     callback = std::make_shared<Callback>();
    FrameGraphData data;
    for (uint32_t i = 0; i < 2; ++i) {
        FrameCustomPass pass;
        pass.encoder    = callback;
        pass.sideEffect = true;
        data.passes.emplace_back(std::move(pass));
    }
    const auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto lease    = std::get<DeviceFrameLease>(begun);
    auto       compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto       plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    const auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    EXPECT_FALSE(plan);
    const auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<EncodingFailed>(collected));
    EXPECT_EQ(std::get<EncodingFailed>(collected).error.code, FrameErrorCode::ENCODE_FAILED);
    EXPECT_EQ(std::get<EncodingFailed>(collected).error.cause.code, GpuErrorCode::INVALID_ARGUMENT);
    EXPECT_EQ(callback->calls, 1u);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    EXPECT_TRUE(std::holds_alternative<DeviceFrameLease>(context->TryBeginSlot()));
}

TEST_F(AuroraMetalTest, ComputeInputValidationPreservesLease)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    const char                         *source = R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void CSMain(constant uint &input [[buffer(0)]], device uint *output [[buffer(1)]], uint id [[thread_position_in_grid]]) {
    output[id] = input + id;
}
)MSL";
    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    for (uint32_t fault = 0; fault < 10; ++fault) {
        SCOPED_TRACE(fault);
        ShaderReflection reflection;
        ShaderResource   uniform;
        uniform.name   = "input";
        uniform.type   = ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
        uniform.stages = ShaderStageFlagBit::CS;
        reflection.resources.push_back(uniform);
        reflection.blocks.push_back(FixtureUniformBlock(0, 0, "input", false));
        reflection.nativeBindings.push_back({0, 0, ShaderStageFlagBit::CS, 0, ShaderNativeCategory::METAL_BUFFER});
        ShaderResource storage;
        storage.name          = "output";
        storage.type          = ShaderResourceType::STORAGE_BUFFER;
        storage.binding       = 1;
        storage.access        = ShaderResourceAccess::READ_WRITE;
        storage.bufferKind    = ShaderBufferKind::STRUCTURED;
        storage.elementStride = 4;
        storage.stages        = ShaderStageFlagBit::CS;
        reflection.resources.push_back(storage);
        reflection.nativeBindings.push_back({0, 1, ShaderStageFlagBit::CS, 1, ShaderNativeCategory::METAL_BUFFER});
        reflection.threadGroupSize[0] = reflection.threadGroupSize[1] = reflection.threadGroupSize[2] = 1;
        if (fault == 6)
            reflection.threadGroupSize[0] = 0;
        if (fault == 7)
            reflection.threadGroupSize[0] = UINT32_MAX;
        if (fault == 9)
            reflection.threadGroupSize[0] = reflection.threadGroupSize[1] = 1024;
        ShaderPtr shader;
        if (fault == 0) {
            reflection.resources[0].stages     = ShaderStageFlagBit::VS;
            reflection.resources[1].stages     = ShaderStageFlagBit::FS;
            reflection.nativeBindings[0].stage = ShaderStageFlagBit::VS;
            reflection.nativeBindings[1].stage = ShaderStageFlagBit::FS;
            shader                             = MakeMetalFixtureShader(device, R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 VSMain(uint id [[vertex_id]], constant uint &input [[buffer(0)]]) {
    return float4(float(id) + float(input), 0, 0, 1);
}
fragment float4 FSMain(device uint *output [[buffer(1)]]) {
    output[0] = 1; return float4(1);
}
)MSL",
                                                                        reflection, true);
        } else {
            shader = MakeMetalFixtureShader(device, source, reflection, false);
        }
        ASSERT_TRUE(shader);
        Buffer::Descriptor desc;
        desc.size   = 512;
        desc.usage  = fault == 1 ? BufferUsageFlagBit::TRANSFER_SRC : BufferUsageFlagBit::UNIFORM;
        desc.memory = fault == 8 ? static_cast<MemoryType>(255) : MemoryType::CPU_TO_GPU;
        auto input  = BufferPtr(device->CreateBuffer(desc));
        ASSERT_TRUE(input);
        desc.usage  = fault == 4 ? BufferUsageFlagBit::TRANSFER_DST : BufferUsageFlagBit::STORAGE;
        desc.memory = MemoryType::GPU_ONLY;
        auto output = BufferPtr(device->CreateBuffer(desc));
        ASSERT_TRUE(output);
        FrameGraphData data;
        data.buffers.push_back({input, 512, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true});
        data.buffers.push_back({output, 512, CopyBufferState::COMMON, CopyBufferState::COMMON, false});
        FrameComputePass pass;
        pass.shader  = std::move(shader);
        pass.dispatch = CmdDispatch{1, 1, 1};
        ComputeBindingDraft bindings;
        bindings.buffers.push_back(
            {0, 0, {{kGraphId, 0}, fault == 2 ? 4u : 0u, 16}, fault == 3 ? 4u : (fault == 5 ? 512u : 0u), FrameAccessMode::READ});
        bindings.buffers.push_back({0, 1, {{kGraphId, 1}, 0, 16}, 0, FrameAccessMode::WRITE});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, std::move(bindings))));
        pass.sideEffect = true;
        data.passes.emplace_back(std::move(pass));
        const auto begun = context->TryBeginSlot();
        ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
        const auto lease    = std::get<DeviceFrameLease>(begun);
        const auto compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        EXPECT_EQ(std::get<FrameError>(compiled).code, fault == 6 ? FrameErrorCode::UNSUPPORTED : FrameErrorCode::INVALID_ARGUMENT)
            << std::get<FrameError>(compiled).message;
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    }
}

TEST_F(AuroraMetalTest, StorageDynamicOffsetsUseNativeTypeAlignment)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    const char      *source = R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void CSMain(device const uint *input [[buffer(0)]], device uint *output [[buffer(1)]]) {
    output[0] = input[0];
}
)MSL";
    ShaderReflection reflection;
    ShaderResource   inputResource;
    inputResource.name          = "input";
    inputResource.type          = ShaderResourceType::STORAGE_BUFFER_DYNAMIC;
    inputResource.access        = ShaderResourceAccess::READ_ONLY;
    inputResource.bufferKind    = ShaderBufferKind::STRUCTURED;
    inputResource.elementStride = 4;
    inputResource.stages        = ShaderStageFlagBit::CS;
    ShaderResource outputResource;
    outputResource.name           = "output";
    outputResource.access         = ShaderResourceAccess::READ_WRITE;
    outputResource.bufferKind     = ShaderBufferKind::STRUCTURED;
    outputResource.elementStride  = 4;
    outputResource.stages         = ShaderStageFlagBit::CS;
    outputResource.type           = ShaderResourceType::STORAGE_BUFFER;
    outputResource.binding        = 1;
    reflection.resources          = {inputResource, outputResource};
    reflection.nativeBindings     = {{0, 0, ShaderStageFlagBit::CS, 0, ShaderNativeCategory::METAL_BUFFER},
                                     {0, 1, ShaderStageFlagBit::CS, 1, ShaderNativeCategory::METAL_BUFFER}};
    reflection.threadGroupSize[0] = reflection.threadGroupSize[1] = reflection.threadGroupSize[2] = 1;
    const auto shader = MakeMetalFixtureShader(device, source, reflection, false);
    ASSERT_TRUE(shader);
    Buffer::Descriptor desc;
    desc.size        = 16;
    desc.usage       = BufferUsageFlagBit::STORAGE;
    desc.memory      = MemoryType::CPU_TO_GPU;
    const auto input = BufferPtr(device->CreateBuffer(desc));
    ASSERT_TRUE(input);
    const std::array<uint32_t, 4> values{10, 20, 30, 40};
    auto                         *mapped = input->Map();
    ASSERT_TRUE(mapped);
    std::memcpy(mapped, values.data(), sizeof(values));
    input->UnMap();
    desc.memory       = MemoryType::GPU_TO_CPU;
    const auto output = BufferPtr(device->CreateBuffer(desc));
    ASSERT_TRUE(output);
    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    for (uint32_t offset : {1u, 4u}) {
        FrameGraphData data;
        data.buffers.push_back({input, 16, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true});
        data.buffers.push_back({output, 16, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
        FrameComputePass pass;
        pass.shader  = shader;
        ComputeBindingDraft bindings;
        bindings.buffers = {{0, 0, {{kGraphId, 0}, 4, 4}, offset, FrameAccessMode::READ}, {0, 1, {{kGraphId, 1}, 0, 4}, 0, FrameAccessMode::WRITE}};
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, std::move(bindings))));
        data.passes.emplace_back(std::move(pass));
        data.exports.push_back({{kGraphId, 1}, 0, 4});
        auto begun = context->TryBeginSlot();
        ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
        const auto lease    = std::get<DeviceFrameLease>(begun);
        auto       compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
        if (offset == 1) {
            ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
            EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::COMPILE_FAILED);
            EXPECT_NE(std::get<FrameError>(compiled).message.find("Compute storage buffer range does not match the shader storage shape"),
                      std::string::npos);
            EXPECT_NE(std::get<FrameError>(compiled).message.find("pass=0"), std::string::npos);
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
            continue;
        }
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
        plan.reset();
        ASSERT_TRUE(WaitForCompletion(*context));
        const auto *result = output->Map();
        ASSERT_TRUE(result);
        uint32_t value = 0;
        std::memcpy(&value, result, sizeof(value));
        EXPECT_EQ(value, 30u);
        output->UnMap();
    }
}

TEST_F(AuroraMetalTest, CustomWithoutResourcesExecutesAndRejectsForgedImageUsage)
{
    class Callback final : public FrameCustomPassEncoder {
    public:
        mutable uint32_t     calls = 0;
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            ++calls;
            return FrameOperationComplete{};
        }
    };
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto            callback = std::make_shared<Callback>();
    FrameCustomPass pass;
    pass.encoder    = callback;
    pass.sideEffect = true;
    FrameGraphData data;
    data.passes.emplace_back(pass);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, data));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    plan.reset();
    ASSERT_TRUE(WaitForCompletion(*context));
    EXPECT_EQ(callback->calls, 1u);

    FrameGraphImage image;
    image.descriptor.extent = {4, 4, 1};
    image.descriptor.format = PixelFormat::RGBA8_UNORM;
    image.descriptor.usage  = ImageUsageFlagBit::SAMPLED;
    image.image             = ImagePtr(device->CreateImage(image.descriptor));
    ASSERT_TRUE(image.image);
    image.descriptor.usage = ImageUsageFlagBit::STORAGE;
    image.initial = image.final = ImageLayout::GENERAL;
    image.initialized           = true;
    data.images.push_back(image);
    pass.images.push_back({0, 0, {kGraphId, 0}, {}, FrameAccessMode::READ, FrameImageBindingKind::STORAGE});
    data.passes[0] = pass;
    begun          = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
    EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::INVALID_ARGUMENT);
    EXPECT_EQ(callback->calls, 1u);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(std::get<DeviceFrameLease>(begun))));
}

TEST_F(AuroraMetalTest, FrameContextResolvesMsaa)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    Image::Descriptor msaaDesc;
    msaaDesc.format  = PixelFormat::RGBA8_UNORM;
    msaaDesc.extent  = {kSize, kSize, 1};
    msaaDesc.samples = SampleCount::X4;
    msaaDesc.usage   = ImageUsageFlagBit::RENDER_TARGET;
    msaaDesc.memory  = MemoryType::GPU_ONLY;
    ImagePtr msaa(device->CreateImage(msaaDesc));
    ASSERT_NE(msaa, nullptr);

    Image::Descriptor resolveDesc;
    resolveDesc.format  = PixelFormat::RGBA8_UNORM;
    resolveDesc.extent  = {kSize, kSize, 1};
    resolveDesc.samples = SampleCount::X1;
    resolveDesc.usage   = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    resolveDesc.memory  = MemoryType::GPU_ONLY;
    ImagePtr resolve(device->CreateImage(resolveDesc));
    ASSERT_NE(resolve, nullptr);

    Buffer::Descriptor bufferDesc;
    bufferDesc.size   = kSize * kSize * 4;
    bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(bufferDesc));
    ASSERT_NE(readback, nullptr);

    FrameGraphData   data;
    FrameGraphBuffer buffer;
    buffer.buffer  = readback;
    buffer.size    = bufferDesc.size;
    buffer.initial = CopyBufferState::COMMON;
    buffer.final   = CopyBufferState::HOST_READ;
    data.buffers.push_back(buffer);

    FrameGraphImage msaaImage;
    msaaImage.image      = FrameImageReference(msaa);
    msaaImage.descriptor = msaaDesc;
    msaaImage.initial    = ImageLayout::UNDEFINED;
    msaaImage.final      = ImageLayout::COLOR_ATTACHMENT;
    data.images.push_back(msaaImage);

    FrameGraphImage resolveImage;
    resolveImage.image      = FrameImageReference(resolve);
    resolveImage.descriptor = resolveDesc;
    resolveImage.initial    = ImageLayout::UNDEFINED;
    resolveImage.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(resolveImage);

    FrameRasterPass raster;
    raster.color        = GraphImageHandle{kGraphId, 0};
    raster.colorResolve = RasterColorResolve{GraphImageHandle{kGraphId, 1}, {}};
    raster.load         = LoadOp::CLEAR;
    raster.clear        = ClearValue(0.2f, 0.4f, 0.8f, 1.0f);
    data.passes.push_back(raster);

    BufferImageCopyPass copy;
    copy.buffer                 = GraphBufferHandle{kGraphId, 0};
    copy.image                  = GraphImageHandle{kGraphId, 1};
    copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.imageExtent     = {kSize, kSize, 1};
    copy.region.subRange.layers = 1;
    data.passes.push_back(copy);
    data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, bufferDesc.size});

    auto graph   = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));

    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));

    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded  = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    auto submitted = context->Submit(recorded);
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(submitted));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    for (uint32_t i = 0; i < kSize * kSize; ++i) {
        EXPECT_EQ(pixels[i * 4 + 0], 51);
        EXPECT_EQ(pixels[i * 4 + 1], 102);
        EXPECT_EQ(pixels[i * 4 + 2], 204);
        EXPECT_EQ(pixels[i * 4 + 3], 255);
    }
    readback->UnMap();
}

TEST_F(AuroraMetalTest, ResolveHonorsColorAndDepthStoreActions)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    ShaderReflection reflection;
    ShaderResource   depthResource;
    depthResource.name    = "depth";
    depthResource.type    = ShaderResourceType::SAMPLED_IMAGE;
    depthResource.stages  = ShaderStageFlagBit::FS;
    depthResource.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 1, false, false};
    reflection.resources.push_back(depthResource);
    ShaderResource samplerResource;
    samplerResource.name    = "sam";
    samplerResource.type    = ShaderResourceType::SAMPLER;
    samplerResource.binding = 1;
    samplerResource.sampler = ShaderSamplerType::REGULAR;
    samplerResource.stages  = ShaderStageFlagBit::FS;
    reflection.resources.push_back(samplerResource);
    reflection.nativeBindings = {{0, 0, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_TEXTURE},
                                 {0, 1, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_SAMPLER}};
    const auto shader         = MakeFullscreenShader(device, R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 VSMain(uint id [[vertex_id]]) {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}
fragment float4 FSMain(float4 p [[position]], depth2d<float> depth [[texture(0)]], sampler sam [[sampler(0)]]) {
    float d = depth.sample(sam, p.xy / 8, level(0));
    return float4(d, d, d, 1);
}
)MSL",
                                                     &reflection);
    ASSERT_TRUE(shader);
    Sampler::Descriptor samplerDesc;
    samplerDesc.minFilter  = samplerDesc.magFilter = Filter::NEAREST;
    samplerDesc.mipmapMode = MipFilter::NEAREST;
    const SamplerPtr sampler(device->CreateSampler(samplerDesc));
    ASSERT_TRUE(sampler);
    constexpr uint64_t imageBytes = kSize * kSize * 4;
    for (const auto store : {StoreOp::DONT_CARE, StoreOp::STORE}) {
        SCOPED_TRACE(static_cast<uint32_t>(store));
        Image::Descriptor colorDesc;
        colorDesc.format         = PixelFormat::RGBA8_UNORM;
        colorDesc.extent         = {kSize, kSize, 1};
        colorDesc.samples        = SampleCount::X4;
        colorDesc.usage          = ImageUsageFlagBit::RENDER_TARGET;
        auto depthDesc           = colorDesc;
        depthDesc.format         = PixelFormat::D32;
        depthDesc.usage          = ImageUsageFlagBit::DEPTH_STENCIL;
        auto colorResolveDesc    = colorDesc;
        colorResolveDesc.samples = SampleCount::X1;
        colorResolveDesc.usage |= ImageUsageFlagBit::TRANSFER_SRC;
        auto depthResolveDesc    = depthDesc;
        depthResolveDesc.samples = SampleCount::X1;
        depthResolveDesc.usage |= ImageUsageFlagBit::SAMPLED;
        const std::array descriptors{colorDesc, depthDesc, colorResolveDesc, depthResolveDesc, colorResolveDesc};
        FrameGraphData   data;
        for (const auto &desc : descriptors) {
            const ImagePtr image(device->CreateImage(desc));
            ASSERT_TRUE(image);
            FrameGraphImage input;
            input.image      = FrameImageReference(image);
            input.descriptor = desc;
            input.initial    = ImageLayout::UNDEFINED;
            input.final      = ImageLayout::GENERAL;
            data.images.push_back(std::move(input));
        }
        Buffer::Descriptor bufferDesc;
        bufferDesc.size   = imageBytes * 2;
        bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
        bufferDesc.memory = MemoryType::CPU_TO_GPU;
        const BufferPtr readback(device->CreateBuffer(bufferDesc));
        ASSERT_TRUE(readback);
        data.buffers.push_back({readback, bufferDesc.size, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
        FrameRasterPass raster;
        raster.color          = {kGraphId, 0};
        raster.load           = LoadOp::CLEAR;
        raster.store          = store;
        raster.clear          = ClearValue(0.2f, 0.4f, 0.8f, 1);
        raster.colorResolve   = RasterColorResolve{{kGraphId, 2}, {}};
        raster.depth          = RasterDepthAttachment{{kGraphId, 1}, LoadOp::CLEAR, store, 0.25f, {}};
        raster.depth->resolve = RasterDepthResolve{{kGraphId, 3}, {}, DepthResolveMode::MINIMUM};
        data.passes.emplace_back(raster);
        if (store == StoreOp::STORE) {
            raster.load         = LoadOp::LOAD;
            raster.store        = StoreOp::DONT_CARE;
            raster.depth->load  = LoadOp::LOAD;
            raster.depth->store = StoreOp::DONT_CARE;
            data.passes.emplace_back(std::move(raster));
        }
        FrameRasterPass sample;
        sample.color = {kGraphId, 4};
        sample.load  = LoadOp::CLEAR;
        RasterDraw draw;
        draw.shader              = shader;
        draw.command.vertexCount = 3;
        RasterBindingDraft bindings;
        bindings.images   = {{0, 0, {kGraphId, 3}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}}};
        bindings.samplers = {{0, 1, sampler}};
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
        sample.draws.push_back(std::move(draw));
        data.passes.emplace_back(std::move(sample));
        for (uint32_t i = 0; i < 2; ++i) {
            BufferImageCopyPass copy;
            copy.buffer                 = {kGraphId, 0};
            copy.image                  = {kGraphId, i ? 4u : 2u};
            copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
            copy.region.bufferOffset    = imageBytes * i;
            copy.region.imageExtent     = {kSize, kSize, 1};
            copy.region.subRange.layers = 1;
            data.passes.emplace_back(copy);
        }
        data.exports.push_back({{kGraphId, 0}, 0, bufferDesc.size});
        std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
        ASSERT_TRUE(context);
        const auto begun = context->TryBeginSlot();
        ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
        auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
        if (const auto *error = std::get_if<FrameError>(&compiled))
            FAIL() << error->message;
        auto       plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        const auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        EXPECT_FALSE(plan);
        auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
        ASSERT_TRUE(WaitForCompletion(*context));
        const auto *pixels = readback->Map();
        ASSERT_TRUE(pixels);
        for (uint32_t pixel = 0; pixel < kSize * kSize; ++pixel) {
            EXPECT_EQ(pixels[pixel * 4], 51u);
            EXPECT_EQ(pixels[pixel * 4 + 1], 102u);
            EXPECT_EQ(pixels[pixel * 4 + 2], 204u);
            EXPECT_EQ(pixels[pixel * 4 + 3], 255u);
            for (uint32_t channel = 0; channel < 3; ++channel)
                EXPECT_NEAR(pixels[imageBytes + pixel * 4 + channel], 64, 1);
            EXPECT_EQ(pixels[imageBytes + pixel * 4 + 3], 255u);
        }
        readback->UnMap();
    }
}

TEST_F(AuroraMetalTest, FrameContextClearsDepthAttachment)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    Image::Descriptor colorDesc;
    colorDesc.format = PixelFormat::RGBA8_UNORM;
    colorDesc.extent = {kSize, kSize, 1};
    colorDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    colorDesc.memory = MemoryType::GPU_ONLY;
    ImagePtr color(device->CreateImage(colorDesc));
    ASSERT_NE(color, nullptr);

    Image::Descriptor depthDesc;
    depthDesc.format = PixelFormat::D32;
    depthDesc.extent = {kSize, kSize, 1};
    depthDesc.usage  = ImageUsageFlagBit::DEPTH_STENCIL;
    depthDesc.memory = MemoryType::GPU_ONLY;
    ImagePtr depth(device->CreateImage(depthDesc));
    ASSERT_NE(depth, nullptr);

    Buffer::Descriptor bufferDesc;
    bufferDesc.size   = kSize * kSize * 4;
    bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(bufferDesc));
    ASSERT_NE(readback, nullptr);

    FrameGraphData   data;
    FrameGraphBuffer buffer;
    buffer.buffer  = readback;
    buffer.size    = bufferDesc.size;
    buffer.initial = CopyBufferState::COMMON;
    buffer.final   = CopyBufferState::HOST_READ;
    data.buffers.push_back(buffer);

    FrameGraphImage colorImage;
    colorImage.image      = FrameImageReference(color);
    colorImage.descriptor = colorDesc;
    colorImage.initial    = ImageLayout::UNDEFINED;
    colorImage.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(colorImage);

    FrameGraphImage depthImage;
    depthImage.image      = FrameImageReference(depth);
    depthImage.descriptor = depthDesc;
    depthImage.initial    = ImageLayout::UNDEFINED;
    depthImage.final      = ImageLayout::DEPTH_STENCIL_ATTACHMENT;
    data.images.push_back(depthImage);

    FrameRasterPass raster;
    raster.color = GraphImageHandle{kGraphId, 0};
    raster.load  = LoadOp::CLEAR;
    raster.clear = ClearValue(0.2f, 0.4f, 0.8f, 1.0f);
    raster.depth = RasterDepthAttachment{GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE, 1.0f, {}};
    data.passes.push_back(raster);

    BufferImageCopyPass copy;
    copy.buffer                 = GraphBufferHandle{kGraphId, 0};
    copy.image                  = GraphImageHandle{kGraphId, 0};
    copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.imageExtent     = {kSize, kSize, 1};
    copy.region.subRange.layers = 1;
    data.passes.push_back(copy);
    data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, bufferDesc.size});

    auto graph   = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    EXPECT_EQ(pixels[0], 51);
    EXPECT_EQ(pixels[1], 102);
    EXPECT_EQ(pixels[2], 204);
    readback->UnMap();
}

TEST_F(AuroraMetalTest, FrameContextKeepsTwoSlotsInFlight)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    Image::Descriptor imageDesc;
    imageDesc.format = PixelFormat::RGBA8_UNORM;
    imageDesc.extent = {kSize, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    imageDesc.memory = MemoryType::GPU_ONLY;
    ImagePtr image(device->CreateImage(imageDesc));
    ASSERT_NE(image, nullptr);

    auto makeReadback = [&]() {
        Buffer::Descriptor desc;
        desc.size   = kSize * kSize * 4;
        desc.usage  = BufferUsageFlagBit::TRANSFER_DST;
        desc.memory = MemoryType::CPU_TO_GPU;
        return BufferPtr(device->CreateBuffer(desc));
    };
    auto makeGraph = [&](const BufferPtr &readback) {
        FrameGraphData   data;
        FrameGraphBuffer buffer;
        buffer.buffer  = readback;
        buffer.size    = kSize * kSize * 4;
        buffer.initial = CopyBufferState::COMMON;
        buffer.final   = CopyBufferState::HOST_READ;
        data.buffers.push_back(buffer);

        FrameGraphImage target;
        target.image      = FrameImageReference(image);
        target.descriptor = imageDesc;
        target.initial    = ImageLayout::UNDEFINED;
        target.final      = ImageLayout::TRANSFER_SRC;
        data.images.push_back(target);

        FrameRasterPass raster;
        raster.color = GraphImageHandle{kGraphId, 0};
        raster.load  = LoadOp::CLEAR;
        raster.clear = ClearValue(0.2f, 0.4f, 0.8f, 1.0f);
        data.passes.push_back(raster);

        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraphId, 0};
        copy.image                  = GraphImageHandle{kGraphId, 0};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
        data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, kSize * kSize * 4});
        return std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    };

    BufferPtr readbacks[2] = {makeReadback(), makeReadback()};
    ASSERT_NE(readbacks[0], nullptr);
    ASSERT_NE(readbacks[1], nullptr);
    auto context = device->CreateFrameContext({2, 1, 1});
    ASSERT_NE(context, nullptr);

    for (uint32_t i = 0; i < 2; ++i) {
        auto begun = context->TryBeginSlot();
        ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
        auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), makeGraph(readbacks[i]));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    }

    size_t completed = 0;
    for (uint32_t i = 0; i < 2000 && completed < 2; ++i) {
        std::array<FrameCompletion, 2> completions{};
        const auto                     count = context->PollCompleted(completions);
        for (size_t c = 0; c < count; ++c)
            EXPECT_EQ(completions[c].status, FrameCompletionStatus::COMPLETE);
        completed += count;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(completed, 2u);

    for (auto &readback : readbacks) {
        auto *pixels = readback->Map();
        ASSERT_NE(pixels, nullptr);
        EXPECT_EQ(pixels[0], 51);
        EXPECT_EQ(pixels[1], 102);
        EXPECT_EQ(pixels[2], 204);
        readback->UnMap();
    }
}

TEST_F(AuroraMetalTest, FrameContextRendersSelectedMipLayer)
{
    constexpr uint32_t baseSize = 16;
    auto              *device   = GetDevice();
    ASSERT_NE(device, nullptr);

    Image::Descriptor imageDesc;
    imageDesc.format      = PixelFormat::RGBA8_UNORM;
    imageDesc.extent      = {baseSize, baseSize, 1};
    imageDesc.mipLevels   = 2;
    imageDesc.arrayLayers = 2;
    imageDesc.usage       = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    imageDesc.memory      = MemoryType::GPU_ONLY;
    ImagePtr image(device->CreateImage(imageDesc));
    ASSERT_NE(image, nullptr);

    Buffer::Descriptor bufferDesc;
    bufferDesc.size   = kSize * kSize * 4;
    bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(bufferDesc));
    ASSERT_NE(readback, nullptr);

    FrameGraphData   data;
    FrameGraphBuffer buffer;
    buffer.buffer  = readback;
    buffer.size    = bufferDesc.size;
    buffer.initial = CopyBufferState::COMMON;
    buffer.final   = CopyBufferState::HOST_READ;
    data.buffers.push_back(buffer);

    FrameGraphImage target;
    target.image      = FrameImageReference(image);
    target.descriptor = imageDesc;
    target.initial    = ImageLayout::UNDEFINED;
    target.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(target);

    FrameRasterPass raster;
    raster.color     = GraphImageHandle{kGraphId, 0};
    raster.colorView = RasterAttachmentView{1, 1};
    raster.load      = LoadOp::CLEAR;
    raster.clear     = ClearValue(0.2f, 0.4f, 0.8f, 1.0f);
    data.passes.push_back(raster);

    BufferImageCopyPass copy;
    copy.buffer                    = GraphBufferHandle{kGraphId, 0};
    copy.image                     = GraphImageHandle{kGraphId, 0};
    copy.direction                 = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.subRange.level     = 1;
    copy.region.subRange.baseLayer = 1;
    copy.region.subRange.layers    = 1;
    copy.region.imageExtent        = {kSize, kSize, 1};
    data.passes.push_back(copy);
    data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, bufferDesc.size});

    auto graph   = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    EXPECT_EQ(pixels[0], 51);
    EXPECT_EQ(pixels[1], 102);
    EXPECT_EQ(pixels[2], 204);
    readback->UnMap();
}

TEST_F(AuroraMetalTest, FrameContextResolvesDepth)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    Image::Descriptor colorDesc;
    colorDesc.format  = PixelFormat::RGBA8_UNORM;
    colorDesc.extent  = {kSize, kSize, 1};
    colorDesc.usage   = ImageUsageFlagBit::RENDER_TARGET;
    colorDesc.samples = SampleCount::X4;
    colorDesc.memory  = MemoryType::GPU_ONLY;
    ImagePtr color(device->CreateImage(colorDesc));
    ASSERT_NE(color, nullptr);

    Image::Descriptor depthDesc;
    depthDesc.format  = PixelFormat::D32;
    depthDesc.extent  = {kSize, kSize, 1};
    depthDesc.samples = SampleCount::X4;
    depthDesc.usage   = ImageUsageFlagBit::DEPTH_STENCIL;
    depthDesc.memory  = MemoryType::GPU_ONLY;
    ImagePtr depth(device->CreateImage(depthDesc));
    ASSERT_NE(depth, nullptr);

    Image::Descriptor resolveDesc;
    resolveDesc.format = PixelFormat::D32;
    resolveDesc.extent = {kSize, kSize, 1};
    resolveDesc.usage  = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::TRANSFER_SRC;
    resolveDesc.memory = MemoryType::GPU_ONLY;
    ImagePtr resolved(device->CreateImage(resolveDesc));
    ASSERT_NE(resolved, nullptr);

    Image::Descriptor colorResolveDesc;
    colorResolveDesc.format = PixelFormat::RGBA8_UNORM;
    colorResolveDesc.extent = {kSize, kSize, 1};
    colorResolveDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    colorResolveDesc.memory = MemoryType::GPU_ONLY;
    ImagePtr colorResolved(device->CreateImage(colorResolveDesc));
    ASSERT_NE(colorResolved, nullptr);

    Buffer::Descriptor bufferDesc;
    bufferDesc.size   = kSize * kSize * 4;
    bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(bufferDesc));
    ASSERT_NE(readback, nullptr);

    FrameGraphData   data;
    FrameGraphBuffer buffer;
    buffer.buffer  = readback;
    buffer.size    = bufferDesc.size;
    buffer.initial = CopyBufferState::COMMON;
    buffer.final   = CopyBufferState::HOST_READ;
    data.buffers.push_back(buffer);

    FrameGraphImage colorImage;
    colorImage.image      = FrameImageReference(color);
    colorImage.descriptor = colorDesc;
    colorImage.initial    = ImageLayout::UNDEFINED;
    colorImage.final      = ImageLayout::COLOR_ATTACHMENT;
    data.images.push_back(colorImage);

    FrameGraphImage depthImage;
    depthImage.image      = FrameImageReference(depth);
    depthImage.descriptor = depthDesc;
    depthImage.initial    = ImageLayout::UNDEFINED;
    depthImage.final      = ImageLayout::DEPTH_STENCIL_ATTACHMENT;
    data.images.push_back(depthImage);

    FrameGraphImage resolvedImage;
    resolvedImage.image      = FrameImageReference(resolved);
    resolvedImage.descriptor = resolveDesc;
    resolvedImage.initial    = ImageLayout::UNDEFINED;
    resolvedImage.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(resolvedImage);

    FrameGraphImage colorResolvedImage;
    colorResolvedImage.image      = FrameImageReference(colorResolved);
    colorResolvedImage.descriptor = colorResolveDesc;
    colorResolvedImage.initial    = ImageLayout::UNDEFINED;
    colorResolvedImage.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(colorResolvedImage);

    FrameRasterPass raster;
    raster.color        = GraphImageHandle{kGraphId, 0};
    raster.load         = LoadOp::CLEAR;
    raster.clear        = ClearValue(0.2f, 0.4f, 0.8f, 1.0f);
    raster.colorResolve = RasterColorResolve{GraphImageHandle{kGraphId, 3}, {}};
    RasterDepthAttachment depthAttachment{GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE, 0.5f, {}};
    depthAttachment.resolve = RasterDepthResolve{GraphImageHandle{kGraphId, 2}, {}, DepthResolveMode::MINIMUM};
    raster.depth            = depthAttachment;
    data.passes.push_back(raster);

    BufferImageCopyPass copy;
    copy.buffer                 = GraphBufferHandle{kGraphId, 0};
    copy.image                  = GraphImageHandle{kGraphId, 3};
    copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.imageExtent     = {kSize, kSize, 1};
    copy.region.subRange.layers = 1;
    data.passes.push_back(copy);
    data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, bufferDesc.size});

    auto graph   = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    if (auto *error = std::get_if<FrameError>(&compiled))
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    EXPECT_EQ(pixels[0], 51);
    EXPECT_EQ(pixels[1], 102);
    EXPECT_EQ(pixels[2], 204);
    readback->UnMap();
}

TEST_F(AuroraMetalTest, FrameContextReusesSlotsAcrossFrames)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    Image::Descriptor imageDesc;
    imageDesc.format = PixelFormat::RGBA8_UNORM;
    imageDesc.extent = {kSize, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    imageDesc.memory = MemoryType::GPU_ONLY;
    ImagePtr image(device->CreateImage(imageDesc));
    ASSERT_NE(image, nullptr);

    Buffer::Descriptor bufferDesc;
    bufferDesc.size   = kSize * kSize * 4;
    bufferDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    bufferDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(bufferDesc));
    ASSERT_NE(readback, nullptr);

    FrameGraphData   data;
    FrameGraphBuffer buffer;
    buffer.buffer  = readback;
    buffer.size    = bufferDesc.size;
    buffer.initial = CopyBufferState::COMMON;
    buffer.final   = CopyBufferState::HOST_READ;
    data.buffers.push_back(buffer);

    FrameGraphImage target;
    target.image      = FrameImageReference(image);
    target.descriptor = imageDesc;
    target.initial    = ImageLayout::UNDEFINED;
    target.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(target);

    FrameRasterPass raster;
    raster.color = GraphImageHandle{kGraphId, 0};
    raster.load  = LoadOp::CLEAR;
    raster.clear = ClearValue(0.2f, 0.4f, 0.8f, 1.0f);
    data.passes.push_back(raster);

    BufferImageCopyPass copy;
    copy.buffer                 = GraphBufferHandle{kGraphId, 0};
    copy.image                  = GraphImageHandle{kGraphId, 0};
    copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.imageExtent     = {kSize, kSize, 1};
    copy.region.subRange.layers = 1;
    data.passes.push_back(copy);
    data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 0}, 0, bufferDesc.size});
    auto graph = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));

    auto context = device->CreateFrameContext({2, 1, 1});
    ASSERT_NE(context, nullptr);
    for (uint32_t frame = 0; frame < 32; ++frame) {
        auto begun = context->TryBeginSlot();
        ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun)) << "frame " << frame;
        auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled)) << "frame " << frame;
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
        ASSERT_TRUE(WaitForCompletion(*context)) << "frame " << frame;

        auto *pixels = readback->Map();
        ASSERT_NE(pixels, nullptr);
        EXPECT_EQ(pixels[0], 51) << "frame " << frame;
        EXPECT_EQ(pixels[1], 102) << "frame " << frame;
        EXPECT_EQ(pixels[2], 204) << "frame " << frame;
        readback->UnMap();
    }
}

TEST_F(AuroraMetalTest, FrameContextSamplesImageThroughView)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    constexpr uint32_t texSize = 8;
    Image::Descriptor  sourceDesc;
    sourceDesc.format = PixelFormat::RGBA8_UNORM;
    sourceDesc.extent = {texSize, texSize, 1};
    sourceDesc.usage  = ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::TRANSFER_DST;
    sourceDesc.memory = MemoryType::GPU_ONLY;
    ImagePtr source(device->CreateImage(sourceDesc));
    ASSERT_NE(source, nullptr);

    Buffer::Descriptor uploadDesc;
    uploadDesc.size   = texSize * texSize * 4;
    uploadDesc.usage  = BufferUsageFlagBit::TRANSFER_SRC;
    uploadDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr upload(device->CreateBuffer(uploadDesc));
    ASSERT_NE(upload, nullptr);
    auto *uploadPixels = upload->Map();
    ASSERT_NE(uploadPixels, nullptr);
    for (uint32_t i = 0; i < texSize * texSize; ++i) {
        uploadPixels[i * 4 + 0] = 0;
        uploadPixels[i * 4 + 1] = 255;
        uploadPixels[i * 4 + 2] = 0;
        uploadPixels[i * 4 + 3] = 255;
    }
    upload->UnMap();

    Image::Descriptor colorDesc;
    colorDesc.format = PixelFormat::RGBA8_UNORM;
    colorDesc.extent = {kSize, kSize, 1};
    colorDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    colorDesc.memory = MemoryType::GPU_ONLY;
    ImagePtr color(device->CreateImage(colorDesc));
    ASSERT_NE(color, nullptr);

    Buffer::Descriptor readbackDesc;
    readbackDesc.size   = kSize * kSize * 4;
    readbackDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    readbackDesc.memory = MemoryType::CPU_TO_GPU;
    BufferPtr readback(device->CreateBuffer(readbackDesc));
    ASSERT_NE(readback, nullptr);

    SamplerPtr sampler(device->CreateSampler({}));
    ASSERT_NE(sampler, nullptr);

    FrameGraphData   data;
    FrameGraphBuffer uploadBuffer;
    uploadBuffer.buffer      = upload;
    uploadBuffer.size        = uploadDesc.size;
    uploadBuffer.initial     = CopyBufferState::COMMON;
    uploadBuffer.final       = CopyBufferState::COPY_SOURCE;
    uploadBuffer.initialized = true;
    data.buffers.push_back(uploadBuffer);

    FrameGraphBuffer readbackBuffer;
    readbackBuffer.buffer  = readback;
    readbackBuffer.size    = readbackDesc.size;
    readbackBuffer.initial = CopyBufferState::COMMON;
    readbackBuffer.final   = CopyBufferState::HOST_READ;
    data.buffers.push_back(readbackBuffer);

    FrameGraphImage sourceImage;
    sourceImage.image      = FrameImageReference(source);
    sourceImage.descriptor = sourceDesc;
    sourceImage.initial    = ImageLayout::UNDEFINED;
    sourceImage.final      = ImageLayout::SHADER_READ_ONLY;
    data.images.push_back(sourceImage);

    FrameGraphImage colorImage;
    colorImage.image      = FrameImageReference(color);
    colorImage.descriptor = colorDesc;
    colorImage.initial    = ImageLayout::UNDEFINED;
    colorImage.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(colorImage);

    BufferImageCopyPass uploadPass;
    uploadPass.buffer                 = GraphBufferHandle{kGraphId, 0};
    uploadPass.image                  = GraphImageHandle{kGraphId, 0};
    uploadPass.direction              = ImageCopyDirection::BUFFER_TO_IMAGE;
    uploadPass.region.imageExtent     = {texSize, texSize, 1};
    uploadPass.region.subRange.layers = 1;
    data.passes.push_back(uploadPass);

    const char      *samplingFragment = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; };
vertex VOut VSMain(uint vid [[vertex_id]]) {
    const float2 positions[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    VOut out;
    out.position = float4(positions[vid], 0.0, 1.0);
    return out;
}
fragment float4 FSMain(VOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler sam [[sampler(0)]]) {
    return tex.sample(sam, float2(0.5, 0.5));
}
)MSL";
    ShaderReflection samplingReflection;
    ShaderResource   sampledResource;
    sampledResource.name               = "tex";
    sampledResource.type               = ShaderResourceType::SAMPLED_IMAGE;
    sampledResource.set                = 0;
    sampledResource.binding            = 0;
    sampledResource.count              = 1;
    sampledResource.texture.dimension  = ShaderTextureDimension::D2;
    sampledResource.texture.scalarType = ShaderScalarType::FLOAT;
    sampledResource.texture.components = 4;
    samplingReflection.resources.push_back(sampledResource);
    ShaderResource samplerResource;
    samplerResource.name    = "sam";
    samplerResource.type    = ShaderResourceType::SAMPLER;
    samplerResource.set     = 0;
    samplerResource.binding = 1;
    samplerResource.count   = 1;
    samplerResource.sampler = ShaderSamplerType::REGULAR;
    samplingReflection.resources.push_back(samplerResource);
    for (auto &resource : samplingReflection.resources)
        resource.stages = ShaderStageFlagBit::FS;
    samplingReflection.nativeBindings = {{0, 0, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_TEXTURE},
                                         {0, 1, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_SAMPLER}};

    auto shader = MakeFullscreenShader(device, samplingFragment, &samplingReflection);
    ASSERT_NE(shader, nullptr);

    FrameRasterPass raster;
    raster.color = GraphImageHandle{kGraphId, 1};
    raster.load  = LoadOp::CLEAR;
    raster.clear = ClearValue(0.2f, 0.4f, 0.8f, 1.0f);
    RasterDraw draw;
    draw.shader  = shader;
    draw.command = {3, 1, 0, 0};
    RasterBindingDraft bindings;
    bindings.images.push_back(RasterImageBinding{0, 0, GraphImageHandle{kGraphId, 0}, RasterImageView{}});
    bindings.samplers.push_back(RasterSamplerBinding{0, 1, sampler});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
    raster.draws.push_back(draw);
    data.passes.push_back(raster);

    BufferImageCopyPass readbackPass;
    readbackPass.buffer                 = GraphBufferHandle{kGraphId, 1};
    readbackPass.image                  = GraphImageHandle{kGraphId, 1};
    readbackPass.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    readbackPass.region.imageExtent     = {kSize, kSize, 1};
    readbackPass.region.subRange.layers = 1;
    data.passes.push_back(readbackPass);
    data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 1}, 0, readbackDesc.size});

    auto graph   = std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), graph);
    if (auto *error = std::get_if<FrameError>(&compiled))
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    EXPECT_EQ(pixels[0], 0);
    EXPECT_EQ(pixels[1], 255);
    EXPECT_EQ(pixels[2], 0);
    EXPECT_EQ(pixels[3], 255);
    readback->UnMap();
}
TEST_F(AuroraMetalTest, RasterCompileRejectsFloatSamplerWithUintImageWithoutSubmitting)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    Image::Descriptor sourceDesc;
    sourceDesc.format = PixelFormat::RGBA32_UINT;
    sourceDesc.extent = {kSize, kSize, 1};
    sourceDesc.usage  = ImageUsageFlagBit::SAMPLED;
    ImagePtr source(device->CreateImage(sourceDesc));
    ASSERT_TRUE(source);
    auto colorDesc   = sourceDesc;
    colorDesc.format = PixelFormat::RGBA8_UNORM;
    colorDesc.usage  = ImageUsageFlagBit::RENDER_TARGET;
    ImagePtr   color(device->CreateImage(colorDesc));
    SamplerPtr sampler(device->CreateSampler({}));
    ASSERT_TRUE(color && sampler);

    ShaderReflection reflection;
    ShaderResource   texture;
    texture.name    = "tex";
    texture.type    = ShaderResourceType::SAMPLED_IMAGE;
    texture.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 4, false, false};
    texture.stages  = ShaderStageFlagBit::FS;
    reflection.resources.push_back(texture);
    ShaderResource sampled;
    sampled.name    = "sam";
    sampled.type    = ShaderResourceType::SAMPLER;
    sampled.binding = 1;
    sampled.sampler = ShaderSamplerType::REGULAR;
    sampled.stages  = ShaderStageFlagBit::FS;
    reflection.resources.push_back(sampled);
    reflection.nativeBindings = {{0, 0, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_TEXTURE},
                                 {0, 1, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_SAMPLER}};
    auto shader               = MakeFullscreenShader(device, R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; };
vertex VOut VSMain(uint vertexId [[vertex_id]]) {
    const float2 positions[3] = {float2(-1, -1), float2(3, -1), float2(-1, 3)};
    return {float4(positions[vertexId], 0, 1)};
}
fragment float4 FSMain(VOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler sam [[sampler(0)]]) {
    return tex.sample(sam, float2(0.5));
}
)MSL",
                                                     &reflection);
    ASSERT_TRUE(shader);
    FrameGraphData  data;
    FrameGraphImage input;
    input.image       = FrameImageReference(source);
    input.descriptor  = sourceDesc;
    input.initial     = ImageLayout::SHADER_READ_ONLY;
    input.final       = ImageLayout::SHADER_READ_ONLY;
    input.initialized = true;
    data.images.push_back(input);
    FrameGraphImage output;
    output.image      = FrameImageReference(color);
    output.descriptor = colorDesc;
    output.final      = ImageLayout::COLOR_ATTACHMENT;
    data.images.push_back(output);
    FrameRasterPass raster;
    raster.color      = {kGraphId, 1};
    raster.sideEffect = true;
    raster.load       = LoadOp::CLEAR;
    RasterDraw draw;
    draw.shader  = shader;
    draw.command = {3, 1, 0, 0};
    RasterBindingDraft bindings;
    bindings.images.push_back({0, 0, {kGraphId, 0}, {}});
    bindings.samplers.push_back({0, 1, sampler});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
    raster.draws.push_back(std::move(draw));
    data.passes.push_back(std::move(raster));

    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto lease    = std::get<DeviceFrameLease>(begun);
    const auto compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
    EXPECT_FALSE(std::get<FrameError>(compiled).message.empty());
    std::array<FrameCompletion, 1> completed;
    EXPECT_EQ(context->PollCompleted(completed), 0u);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto next = std::get<DeviceFrameLease>(begun);
    EXPECT_EQ(next.slot, lease.slot);
    EXPECT_GT(next.generation, lease.generation);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(next)));
}

TEST_F(AuroraMetalTest, ImageCreationHonorsCompressedAndMultisampleCapabilities)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    Image::Descriptor desc;
    desc.extent = {4, 4, 1};
    desc.usage  = ImageUsageFlagBit::SAMPLED;
    for (const auto format : {PixelFormat::BC1_RGBA_UNORM_BLOCK, PixelFormat::BC7_UNORM_BLOCK}) {
        desc.format         = format;
        const auto features = device->GetFormatFeatureFlags(format);
        ImagePtr   image(device->CreateImage(desc));
        EXPECT_EQ(image != nullptr, features.TestBit(PixelFormatFeatureFlagBit::SAMPLE));
        EXPECT_FALSE(features.TestBit(PixelFormatFeatureFlagBit::COLOR));
        desc.samples = SampleCount::X4;
        EXPECT_EQ(device->CreateImage(desc), nullptr);
        desc.samples = SampleCount::X1;
    }
    desc.format      = PixelFormat::RGBA8_UNORM;
    desc.samples     = SampleCount::X4;
    desc.mipLevels   = 2;
    desc.arrayLayers = 2;
    desc.usage       = ImageUsageFlagBit::RENDER_TARGET;
    EXPECT_EQ(device->CreateImage(desc), nullptr);
}

TEST_F(AuroraMetalTest, DepthOnlyArraySliceIsSampledAfterLoad)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);
    Image::Descriptor colorDesc;
    colorDesc.format = PixelFormat::RGBA8_UNORM;
    colorDesc.extent = {kSize, kSize, 1};
    colorDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    ImagePtr color(device->CreateImage(colorDesc));
    ASSERT_NE(color, nullptr);
    BufferPtr readback(device->CreateBuffer({kSize * kSize * 4, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_NE(readback, nullptr);
    auto            data = BuildClearReadbackGraph(color, colorDesc, readback)->GetData();
    FrameGraphImage depth;
    depth.transient            = true;
    depth.descriptor.extent    = {16, 16, 1};
    depth.descriptor.mipLevels = depth.descriptor.arrayLayers = 2;
    depth.descriptor.format                                   = PixelFormat::D32;
    depth.descriptor.usage                                    = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
    depth.final                                               = ImageLayout::GENERAL;
    data.images.push_back(depth);
    auto depthShader = MakeFullscreenShader(device, R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 VSMain(uint id [[vertex_id]]) {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0.25, 1);
}
fragment void FSMain() {}
)MSL");
    ASSERT_NE(depthShader, nullptr);
    FrameRasterPass write;
    write.depth = RasterDepthAttachment{{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE, 1, {1, 1}};
    RasterDraw draw;
    draw.shader              = depthShader;
    draw.command.vertexCount = 3;
    draw.depth               = {true, true, CompareOp::LESS_OR_EQUAL};
    draw.scissor             = {{0, 0}, {4, 8}};
    write.draws.push_back(draw);
    auto load        = write;
    load.depth->load = LoadOp::LOAD;
    load.draws.clear();
    ShaderReflection reflection;
    ShaderResource   image;
    image.name    = "depth";
    image.stages  = ShaderStageFlagBit::FS;
    image.type    = ShaderResourceType::SAMPLED_IMAGE;
    image.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 1, true, false};
    reflection.resources.push_back(image);
    ShaderResource samplerResource;
    samplerResource.type    = ShaderResourceType::SAMPLER;
    samplerResource.binding = 1;
    samplerResource.sampler = ShaderSamplerType::REGULAR;
    samplerResource.name    = "sam";
    samplerResource.stages  = ShaderStageFlagBit::FS;
    reflection.resources.push_back(samplerResource);
    reflection.nativeBindings = {{0, 0, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_TEXTURE},
                                 {0, 1, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_SAMPLER}};
    auto sampleShader         = MakeFullscreenShader(device, R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 VSMain(uint id [[vertex_id]]) {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}
fragment float4 FSMain(float4 p [[position]], depth2d_array<float> depth [[texture(0)]], sampler sam [[sampler(0)]]) {
    float d = depth.sample(sam, p.xy / 8, 0, level(0));
    return float4(d, d, d, 1);
}
)MSL",
                                                     &reflection);
    ASSERT_NE(sampleShader, nullptr);
    Sampler::Descriptor samplerDesc;
    samplerDesc.minFilter = samplerDesc.magFilter = Filter::NEAREST;
    samplerDesc.mipmapMode                        = MipFilter::NEAREST;
    SamplerPtr sampler(device->CreateSampler(samplerDesc));
    ASSERT_NE(sampler, nullptr);
    draw                     = {};
    draw.shader              = sampleShader;
    draw.command.vertexCount = 3;
    RasterBindingDraft bindings;
    bindings.images   = {{0, 0, {kGraphId, 1}, {ImageViewType::VIEW_2D_ARRAY, 1, 1, 1, 1}}};
    bindings.samplers = {{0, 1, sampler}};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
    std::get<FrameRasterPass>(data.passes[0]).draws.push_back(draw);
    const auto repeatedSample = data.passes[0];
    auto       repeatedCopy   = std::get<BufferImageCopyPass>(data.passes[1]);
    data.passes.insert(data.passes.begin(), {FrameGraphPass{write}, FrameGraphPass{load}});
    const BufferPtr rewrittenReadback(device->CreateBuffer({kSize * kSize * 4, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(rewrittenReadback);
    data.buffers.push_back({rewrittenReadback, kSize * kSize * 4, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    write.draws.clear();
    write.depth->clear = 0.75f;
    data.passes.emplace_back(std::move(write));
    data.passes.push_back(repeatedSample);
    repeatedCopy.buffer = {kGraphId, 1};
    data.passes.emplace_back(repeatedCopy);
    data.exports.push_back({{kGraphId, 1}, 0, kSize * kSize * 4});
    auto context = device->CreateFrameContext({1, 1, 1});
    ASSERT_NE(context, nullptr);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    if (const auto *error = std::get_if<FrameError>(&compiled))
        FAIL() << error->message;
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));
    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    EXPECT_NEAR(pixels[(3 * 8 + 1) * 4], 64, 1);
    EXPECT_EQ(pixels[(3 * 8 + 6) * 4], 255);
    EXPECT_EQ(pixels[(3 * 8 + 1) * 4 + 3], 255);
    EXPECT_EQ(pixels[(3 * 8 + 6) * 4 + 3], 255);
    readback->UnMap();
    pixels = rewrittenReadback->Map();
    ASSERT_NE(pixels, nullptr);
    for (uint32_t pixel = 0; pixel < kSize * kSize; ++pixel) {
        for (uint32_t channel = 0; channel < 3; ++channel)
            EXPECT_NEAR(pixels[pixel * 4 + channel], 191, 1);
        EXPECT_EQ(pixels[pixel * 4 + 3], 255u);
    }
    rewrittenReadback->UnMap();
}

TEST_F(AuroraMetalTest, Bgra8BufferImageCopyRoundTrip)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);

    constexpr uint64_t imageBytes = kSize * kSize * 4;
    Image::Descriptor  imageDesc;
    imageDesc.format = PixelFormat::BGRA8_UNORM;
    imageDesc.extent = {kSize, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::TRANSFER_DST | ImageUsageFlagBit::TRANSFER_SRC;
    const ImagePtr image(device->CreateImage(imageDesc));
    ASSERT_TRUE(image);

    const BufferPtr staging(device->CreateBuffer({imageBytes, BufferUsageFlagBit::TRANSFER_SRC, MemoryType::CPU_TO_GPU}));
    const BufferPtr readback(device->CreateBuffer({imageBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(staging);
    ASSERT_TRUE(readback);

    auto *src = staging->Map();
    ASSERT_NE(src, nullptr);
    for (uint32_t i = 0; i < kSize * kSize; ++i) {
        src[i * 4 + 0] = static_cast<uint8_t>((i * 3 + 17) & 0xffu);
        src[i * 4 + 1] = static_cast<uint8_t>((i * 5 + 41) & 0xffu);
        src[i * 4 + 2] = static_cast<uint8_t>((i * 7 + 89) & 0xffu);
        src[i * 4 + 3] = 255u;
    }
    staging->UnMap();

    FrameGraphData data;
    data.buffers.push_back({staging, imageBytes, CopyBufferState::HOST_WRITE, CopyBufferState::COMMON, true});
    data.buffers.push_back({readback, imageBytes, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    FrameGraphImage target;
    target.image      = FrameImageReference(image);
    target.descriptor = imageDesc;
    target.initial    = ImageLayout::UNDEFINED;
    target.final      = ImageLayout::TRANSFER_SRC;
    data.images.push_back(target);

    BufferImageCopyPass upload;
    upload.buffer                 = GraphBufferHandle{kGraphId, 0};
    upload.image                  = GraphImageHandle{kGraphId, 0};
    upload.direction              = ImageCopyDirection::BUFFER_TO_IMAGE;
    upload.region.imageExtent     = {kSize, kSize, 1};
    upload.region.subRange.layers = 1;
    data.passes.push_back(upload);

    BufferImageCopyPass download;
    download.buffer                 = GraphBufferHandle{kGraphId, 1};
    download.image                  = GraphImageHandle{kGraphId, 0};
    download.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    download.region.imageExtent     = {kSize, kSize, 1};
    download.region.subRange.layers = 1;
    data.passes.push_back(download);

    data.exports.push_back(GraphBufferExport{GraphBufferHandle{kGraphId, 1}, 0, imageBytes});

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    if (const auto *error = std::get_if<FrameError>(&compiled))
        FAIL() << error->message;
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *dst = readback->Map();
    ASSERT_NE(dst, nullptr);
    for (uint32_t i = 0; i < kSize * kSize; ++i) {
        EXPECT_EQ(dst[i * 4 + 0], static_cast<uint8_t>((i * 3 + 17) & 0xffu));
        EXPECT_EQ(dst[i * 4 + 1], static_cast<uint8_t>((i * 5 + 41) & 0xffu));
        EXPECT_EQ(dst[i * 4 + 2], static_cast<uint8_t>((i * 7 + 89) & 0xffu));
        EXPECT_EQ(dst[i * 4 + 3], 255u);
    }
    readback->UnMap();
}

TEST_F(AuroraMetalTest, ImportedDescriptorMismatchAndTransientUsageRejected)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);

    constexpr uint64_t imageBytes = kSize * kSize * 4;
    Image::Descriptor  imageDesc;
    imageDesc.format = PixelFormat::RGBA8_UNORM;
    imageDesc.extent = {kSize, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    const ImagePtr  image(device->CreateImage(imageDesc));
    const BufferPtr readback(device->CreateBuffer({imageBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(image);
    ASSERT_TRUE(readback);

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto lease = std::get<DeviceFrameLease>(begun);

    // Imported buffer size mismatch must be rejected without poisoning the active lease.
    {
        auto data            = BuildClearReadbackGraph(image, imageDesc, readback)->GetData();
        data.buffers[0].size = imageBytes * 2;
        auto compiled        = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::INVALID_ARGUMENT);
    }

    // Imported image descriptor mismatch (format/extent) must be rejected.
    {
        auto data                         = BuildClearReadbackGraph(image, imageDesc, readback)->GetData();
        data.images[0].descriptor.format  = PixelFormat::BGRA8_UNORM;
        auto compiled                     = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::INVALID_ARGUMENT);
    }

    // ImageUsageFlagBit::TRANSIENT is unsupported on FrameGraph images.
    {
        auto data = BuildClearReadbackGraph(image, imageDesc, readback)->GetData();
        data.images[0].descriptor.usage |= ImageUsageFlagBit::TRANSIENT;
        auto compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::INVALID_ARGUMENT);
    }

    // A valid graph on the same lease still compiles, executes, and produces expected clear output.
    auto compiled = context->Compile(lease, BuildClearReadbackGraph(image, imageDesc, readback));
    if (const auto *error = std::get_if<FrameError>(&compiled))
        FAIL() << error->message;
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    EXPECT_NEAR(pixels[0], 64, 1);
    EXPECT_NEAR(pixels[1], 128, 1);
    EXPECT_NEAR(pixels[2], 191, 1);
    EXPECT_EQ(pixels[3], 255u);
    readback->UnMap();
}

TEST_F(AuroraMetalTest, SameLeaseCancelRetryAndDirectFrameContextLifecycle)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);

    constexpr uint64_t imageBytes = kSize * kSize * 4;
    Image::Descriptor  imageDesc;
    imageDesc.format = PixelFormat::RGBA8_UNORM;
    imageDesc.extent = {kSize, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    const ImagePtr  image(device->CreateImage(imageDesc));
    const BufferPtr readback(device->CreateBuffer({imageBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(image);
    ASSERT_TRUE(readback);

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto lease = std::get<DeviceFrameLease>(begun);

    // First compile and dispatch are cancelled before submission.
    auto firstCompiled = context->Compile(lease, BuildClearReadbackGraph(image, imageDesc, readback));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(firstCompiled));
    auto firstPlan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(firstCompiled));
    auto firstDispatched = context->Dispatch(firstPlan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(firstDispatched));
    const auto ticket = std::get<EncodingTicket>(firstDispatched);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(context->Cancel(ticket)));
    ASSERT_TRUE(std::holds_alternative<EncodingCancelled>(context->TryCollect(ticket)));
    ASSERT_TRUE(std::holds_alternative<FrameError>(context->Cancel(ticket)));

    // Re-compiling on the exact same lease after Cancel+Collect must succeed and submit cleanly.
    auto secondData = BuildClearReadbackGraph(image, imageDesc, readback)->GetData();
    std::get<FrameRasterPass>(secondData.passes[0]).clear = ClearValue(1.0f, 0.25f, 0.5f, 1.0f);
    auto secondCompiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(secondData)));
    if (const auto *error = std::get_if<FrameError>(&secondCompiled))
        FAIL() << error->message;
    auto secondPlan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(secondCompiled));
    auto secondDispatched = context->Dispatch(secondPlan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(secondDispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(secondDispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    EXPECT_EQ(pixels[0], 255u);
    EXPECT_NEAR(pixels[1], 64, 1);
    EXPECT_NEAR(pixels[2], 128, 1);
    EXPECT_EQ(pixels[3], 255u);
    readback->UnMap();

    // Verify DirectFrameContext ring advancement and destructor WaitIdle on Metal.
    std::unique_ptr<DirectFrameContext> direct(device->CreateDirectFrameContext({2, 1, 1}));
    ASSERT_TRUE(direct);
    auto *queue = device->GetQueue(QueueType::GRAPHICS);
    ASSERT_TRUE(queue);
    std::unique_ptr<CommandPool> pool(device->CreateCommandPool(QueueType::GRAPHICS));
    ASSERT_TRUE(pool);
    for (uint32_t frame = 0; frame < 2; ++frame) {
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(direct->TryBeginFrame()));
        auto *fence = direct->GetFrameFence();
        ASSERT_NE(fence, nullptr);
        auto *cmd = pool->Allocate();
        ASSERT_NE(cmd, nullptr);
        cmd->Begin();
        cmd->End();
        SubmitInfo submission;
        submission.commandBuffers = {cmd};
        submission.fence          = fence;
        ASSERT_EQ(queue->TrySubmit(submission).status, QueueSubmitStatus::ACCEPTED);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(direct->EndFrame()));
    }
    direct.reset();
}

TEST_F(AuroraMetalTest, ScissorRejectsNonZeroOffsetWithZeroExtentAndHonorsSubRect)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);

    const auto shader = MakeFullscreenShader(device);
    ASSERT_TRUE(shader);

    constexpr uint64_t imageBytes = kSize * kSize * 4;
    Image::Descriptor  imageDesc;
    imageDesc.format = PixelFormat::RGBA8_UNORM;
    imageDesc.extent = {kSize, kSize, 1};
    imageDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    const ImagePtr  image(device->CreateImage(imageDesc));
    const BufferPtr readback(device->CreateBuffer({imageBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(image);
    ASSERT_TRUE(readback);

    auto makeGraph = [&](const Rect2D &scissor) {
        auto  data  = BuildClearReadbackGraph(image, imageDesc, readback)->GetData();
        auto &clear = std::get<FrameRasterPass>(data.passes[0]);
        clear.clear = ClearValue(1.0f, 0.0f, 0.0f, 1.0f);
        RasterDraw draw;
        draw.shader              = shader;
        draw.command.vertexCount = 3;
        draw.scissor             = scissor;
        clear.draws.push_back(std::move(draw));
        return std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data));
    };

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    const auto lease = std::get<DeviceFrameLease>(begun);

    // Partial-zero scissor or zero-extent scissor with non-zero offset must be rejected.
    for (const auto invalid : {Rect2D{{4, 4}, {0, 0}}, Rect2D{{0, 0}, {4, 0}}}) {
        auto compiled = context->Compile(lease, makeGraph(invalid));
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::COMPILE_FAILED);
    }

    // Valid sub-rect scissor clips MakeFullscreenShader's green output to [4,8)x[4,8).
    auto compiled = context->Compile(lease, makeGraph(Rect2D{{4, 4}, {4, 4}}));
    if (const auto *error = std::get_if<FrameError>(&compiled))
        FAIL() << error->message;
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *pixels = readback->Map();
    ASSERT_NE(pixels, nullptr);
    // Corner (0, 0) stays clear red; corner (7, 7) inside scissor receives green.
    EXPECT_EQ(pixels[0], 255u);
    EXPECT_EQ(pixels[1], 0u);
    EXPECT_EQ(pixels[2], 0u);
    EXPECT_EQ(pixels[3], 255u);
    const uint32_t inside = (kSize * kSize - 1) * 4;
    EXPECT_EQ(pixels[inside + 0], 0u);
    EXPECT_EQ(pixels[inside + 1], 255u);
    EXPECT_EQ(pixels[inside + 2], 0u);
    EXPECT_EQ(pixels[inside + 3], 255u);
    readback->UnMap();
}

TEST_F(AuroraMetalTest, TransientHeapAliasingUsesFencesAcrossInterveningPasses)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);
    if (!device->GetCapability().supportsTransientHeapAliasing)
        GTEST_SKIP() << "Metal placement heap aliasing unavailable on this OS/device";

    const auto previousMode = device->GetTransientAliasingMode();
    ASSERT_TRUE(device->SetTransientAliasingMode(TransientAliasingMode::HEAP));

    constexpr uint32_t kW0    = 256;
    constexpr uint32_t kH0    = 256;
    constexpr uint32_t kW1    = 256;
    constexpr uint32_t kH1    = 128;
    constexpr uint64_t kBytes0 = uint64_t(kW0) * kH0 * 4;
    constexpr uint64_t kBytes1 = uint64_t(kW1) * kH1 * 8; // RGBA16_SFLOAT = 8 B/px

    const BufferPtr readback0(device->CreateBuffer({kBytes0, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    const BufferPtr readback1(device->CreateBuffer({kBytes1, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(readback0 && readback1);

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({2, 1, 1}));
    ASSERT_TRUE(context);

    // Run two consecutive frames to verify both initial fence creation and steady-state heap/fence reuse.
    for (uint32_t frame = 0; frame < 2; ++frame) {
        const float r0 = frame == 0 ? 1.0f : 0.25f;
        const float g1 = frame == 0 ? 0.5f : 1.0f;

        FrameGraphData data;
        data.buffers.push_back({readback0, kBytes0, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
        data.buffers.push_back({readback1, kBytes1, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});

        // Image 0: transient 256x256 RGBA8_UNORM (256 KiB), lifetime [0, 1].
        FrameGraphImage img0;
        img0.transient         = true;
        img0.initial           = ImageLayout::UNDEFINED;
        img0.final             = ImageLayout::GENERAL;
        img0.descriptor.format = PixelFormat::RGBA8_UNORM;
        img0.descriptor.extent = {kW0, kH0, 1};
        img0.descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
        data.images.push_back(img0);

        // Image 1: unrelated transient 16x16 RGBA8_UNORM sitting between aliased passes.
        FrameGraphImage imgMid;
        imgMid.transient         = true;
        imgMid.initial           = ImageLayout::UNDEFINED;
        imgMid.final             = ImageLayout::GENERAL;
        imgMid.descriptor.format = PixelFormat::RGBA8_UNORM;
        imgMid.descriptor.extent = {16, 16, 1};
        imgMid.descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
        data.images.push_back(imgMid);

        // Image 2: transient 256x128 RGBA16_SFLOAT (256 KiB, different format/extent), lifetime [3, 4], aliases img0!
        FrameGraphImage img1;
        img1.transient         = true;
        img1.initial           = ImageLayout::UNDEFINED;
        img1.final             = ImageLayout::GENERAL;
        img1.descriptor.format = PixelFormat::RGBA16_SFLOAT;
        img1.descriptor.extent = {kW1, kH1, 1};
        img1.descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
        data.images.push_back(img1);

        ClearImagePass clear0;
        clear0.image = GraphImageHandle{kGraphId, 0};
        clear0.color = ClearValue(r0, 0.0f, 1.0f, 1.0f);
        data.passes.push_back(clear0);

        BufferImageCopyPass copy0;
        copy0.buffer                 = GraphBufferHandle{kGraphId, 0};
        copy0.image                  = GraphImageHandle{kGraphId, 0};
        copy0.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy0.region.imageExtent     = {kW0, kH0, 1};
        copy0.region.subRange.layers = 1;
        data.passes.push_back(copy0);

        // Unrelated intervening pass forces fence tracking to anchor on img0's real last step (copy0), not clearMid.
        ClearImagePass clearMid;
        clearMid.image      = GraphImageHandle{kGraphId, 1};
        clearMid.color      = ClearValue(0.5f, 0.5f, 0.5f, 1.0f);
        clearMid.sideEffect = true;
        data.passes.push_back(clearMid);

        ClearImagePass clear1;
        clear1.image = GraphImageHandle{kGraphId, 2};
        clear1.color = ClearValue(0.0f, g1, 0.25f, 1.0f);
        data.passes.push_back(clear1);

        BufferImageCopyPass copy1;
        copy1.buffer                 = GraphBufferHandle{kGraphId, 1};
        copy1.image                  = GraphImageHandle{kGraphId, 2};
        copy1.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy1.region.imageExtent     = {kW1, kH1, 1};
        copy1.region.subRange.layers = 1;
        data.passes.push_back(copy1);

        data.exports.push_back({GraphBufferHandle{kGraphId, 0}, 0, kBytes0});
        data.exports.push_back({GraphBufferHandle{kGraphId, 1}, 0, kBytes1});

        auto begun = context->TryBeginSlot();
        ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
        auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
        if (const auto *error = std::get_if<FrameError>(&compiled))
            FAIL() << error->message;
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = context->Dispatch(plan);
        ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
        auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
        auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
        ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));

        FrameCompletion completed{};
        bool            done = false;
        for (uint32_t i = 0; i < 2000 && !done; ++i) {
            std::array<FrameCompletion, 1> batch{};
            if (context->PollCompleted(batch) != 0) {
                completed = batch[0];
                done      = true;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        ASSERT_TRUE(done);
        ASSERT_EQ(completed.status, FrameCompletionStatus::COMPLETE);
        EXPECT_EQ(completed.telemetry.aliasingMode, TransientAliasingMode::HEAP);
        EXPECT_GE(completed.telemetry.transientHeapBlocks, 1u);
        EXPECT_GE(completed.telemetry.transientHeapAliases, 1u);
        EXPECT_GE(completed.telemetry.barriers, 1u);

        auto *p0 = readback0->Map();
        ASSERT_NE(p0, nullptr);
        EXPECT_NEAR(p0[0], static_cast<uint8_t>(r0 * 255.0f), 1);
        EXPECT_EQ(p0[1], 0u);
        EXPECT_EQ(p0[2], 255u);
        EXPECT_EQ(p0[3], 255u);
        readback0->UnMap();

        auto *p1 = reinterpret_cast<const uint16_t *>(readback1->Map());
        ASSERT_NE(p1, nullptr);
        // IEEE 754 half-float: 0.0 -> 0x0000, 0.25 -> 0x3400, 0.5 -> 0x3800, 1.0 -> 0x3c00.
        EXPECT_EQ(p1[0], 0x0000u);
        EXPECT_EQ(p1[1], frame == 0 ? 0x3800u : 0x3c00u);
        EXPECT_EQ(p1[2], 0x3400u);
        EXPECT_EQ(p1[3], 0x3c00u);
        readback1->UnMap();
    }
    device->SetTransientAliasingMode(previousMode);
}

TEST_F(AuroraMetalTest, MrtIndependentBlendAndWriteMask)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);

    const char *mrtSource = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; };
struct FOut {
    float4 rt0 [[color(0)]];
    float2 rt1 [[color(1)]];
};
vertex VOut VSMain(uint vid [[vertex_id]]) {
    const float2 positions[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    VOut out;
    out.position = float4(positions[vid], 0.0, 1.0);
    return out;
}
fragment FOut FSMain(VOut in [[stage_in]]) {
    FOut out;
    out.rt0 = float4(0.25, 0.75, 0.5, 1.0);
    out.rt1 = float2(0.5, 1.0);
    return out;
}
)MSL";
    const auto shader = MakeFullscreenShader(device, mrtSource);
    ASSERT_TRUE(shader);

    constexpr uint64_t kBytes0 = kSize * kSize * 4; // RGBA8_UNORM
    constexpr uint64_t kBytes1 = kSize * kSize * 4; // RG16_SFLOAT
    Image::Descriptor  desc0;
    desc0.format = PixelFormat::RGBA8_UNORM;
    desc0.extent = {kSize, kSize, 1};
    desc0.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    Image::Descriptor desc1;
    desc1.format = PixelFormat::RG16_SFLOAT;
    desc1.extent = {kSize, kSize, 1};
    desc1.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;

    const ImagePtr  rt0(device->CreateImage(desc0));
    const ImagePtr  rt1(device->CreateImage(desc1));
    const BufferPtr rb0(device->CreateBuffer({kBytes0, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    const BufferPtr rb1(device->CreateBuffer({kBytes1, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(rt0 && rt1 && rb0 && rb1);

    FrameGraphData data;
    data.buffers.push_back({rb0, kBytes0, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    data.buffers.push_back({rb1, kBytes1, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    data.images.push_back({FrameImageReference(rt0), desc0, ImageLayout::UNDEFINED, ImageLayout::TRANSFER_SRC, false, false});
    data.images.push_back({FrameImageReference(rt1), desc1, ImageLayout::UNDEFINED, ImageLayout::TRANSFER_SRC, false, false});

    FrameRasterPass pass;
    pass.colors.push_back({GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE, ClearValue(0.25f, 0.5f, 0.0f, 1.0f)});
    pass.colors.push_back({GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE, ClearValue(0.0f, 0.0f, 0.0f, 0.0f)});

    RasterDraw draw;
    draw.shader              = shader;
    draw.command.vertexCount = 3;
    // RT0: additive blend with writeMask = R|B (0x5), so R=0.25+0.25=0.5, G stays 0.5, B=0+0.5=0.5, A stays 1.0.
    BlendState blend0;
    blend0.blendEn      = true;
    blend0.srcColor     = BlendFactor::ONE;
    blend0.dstColor     = BlendFactor::ONE;
    blend0.colorBlendOp = BlendOp::ADD;
    blend0.writeMask    = 0x5;
    BlendState blend1;
    blend1.blendEn   = false;
    blend1.writeMask = 0xF;
    draw.blendStates = {blend0, blend1};
    pass.draws.push_back(std::move(draw));
    data.passes.push_back(std::move(pass));

    BufferImageCopyPass copy0;
    copy0.buffer                 = GraphBufferHandle{kGraphId, 0};
    copy0.image                  = GraphImageHandle{kGraphId, 0};
    copy0.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy0.region.imageExtent     = {kSize, kSize, 1};
    copy0.region.subRange.layers = 1;
    data.passes.push_back(copy0);

    BufferImageCopyPass copy1;
    copy1.buffer                 = GraphBufferHandle{kGraphId, 1};
    copy1.image                  = GraphImageHandle{kGraphId, 1};
    copy1.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy1.region.imageExtent     = {kSize, kSize, 1};
    copy1.region.subRange.layers = 1;
    data.passes.push_back(copy1);

    data.exports.push_back({GraphBufferHandle{kGraphId, 0}, 0, kBytes0});
    data.exports.push_back({GraphBufferHandle{kGraphId, 1}, 0, kBytes1});

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    if (const auto *error = std::get_if<FrameError>(&compiled))
        FAIL() << error->message;
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *p0 = rb0->Map();
    ASSERT_NE(p0, nullptr);
    EXPECT_NEAR(p0[0], 128, 2); // R: 0.25 + 0.25 = 0.5
    EXPECT_NEAR(p0[1], 128, 2); // G: masked off, remains 0.5
    EXPECT_NEAR(p0[2], 128, 2); // B: 0.0 + 0.5 = 0.5
    EXPECT_EQ(p0[3], 255u);     // A: masked off, remains 1.0
    rb0->UnMap();

    auto *p1 = reinterpret_cast<const uint16_t *>(rb1->Map());
    ASSERT_NE(p1, nullptr);
    EXPECT_EQ(p1[0], 0x3800u); // 0.5
    EXPECT_EQ(p1[1], 0x3c00u); // 1.0
    rb1->UnMap();
}

TEST_F(AuroraMetalTest, ReadOnlyDepthCoSamplingPreservesDepthAndClearImagePass)
{
    auto *device = GetDevice();
    ASSERT_TRUE(device);

    const char *depthSampleSource = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; };
vertex VOut VSMain(uint vid [[vertex_id]]) {
    const float2 positions[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    VOut out;
    // Depth 0.20 passes LESS against cleared depth 0.50.
    out.position = float4(positions[vid], 0.20, 1.0);
    return out;
}
fragment float4 FSMain(VOut in [[stage_in]], depth2d<float> depthTex [[texture(0)]], sampler sam [[sampler(0)]]) {
    float d = depthTex.sample(sam, float2(0.5, 0.5));
    return float4(d, d, d, 1.0);
}
)MSL";
    ShaderReflection reflection;
    ShaderResource   depthRes;
    depthRes.name    = "depthTex";
    depthRes.type    = ShaderResourceType::SAMPLED_IMAGE;
    depthRes.stages  = ShaderStageFlagBit::FS;
    depthRes.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 1, false, false};
    reflection.resources.push_back(depthRes);
    ShaderResource samRes;
    samRes.name    = "sam";
    samRes.type    = ShaderResourceType::SAMPLER;
    samRes.binding = 1;
    samRes.sampler = ShaderSamplerType::REGULAR;
    samRes.stages  = ShaderStageFlagBit::FS;
    reflection.resources.push_back(samRes);
    reflection.nativeBindings = {{0, 0, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_TEXTURE},
                                 {0, 1, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::METAL_SAMPLER}};

    const auto shader = MakeMetalFixtureShader(device, depthSampleSource, reflection, true);
    ASSERT_TRUE(shader);
    Sampler::Descriptor samplerDesc;
    samplerDesc.minFilter  = samplerDesc.magFilter = Filter::NEAREST;
    samplerDesc.mipmapMode = MipFilter::NEAREST;
    const SamplerPtr sampler(device->CreateSampler(samplerDesc));
    ASSERT_TRUE(sampler);

    constexpr uint64_t kBytes = kSize * kSize * 4;
    Image::Descriptor  colorDesc;
    colorDesc.format = PixelFormat::RGBA8_UNORM;
    colorDesc.extent = {kSize, kSize, 1};
    colorDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    Image::Descriptor depthDesc;
    depthDesc.format = PixelFormat::D32;
    depthDesc.extent = {kSize, kSize, 1};
    depthDesc.usage  = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;

    const ImagePtr  color0(device->CreateImage(colorDesc));
    const ImagePtr  color1(device->CreateImage(colorDesc));
    const BufferPtr rb0(device->CreateBuffer({kBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    const BufferPtr rb1(device->CreateBuffer({kBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(color0 && color1 && rb0 && rb1);

    FrameGraphData data;
    data.buffers.push_back({rb0, kBytes, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    data.buffers.push_back({rb1, kBytes, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    data.images.push_back({FrameImageReference(color0), colorDesc, ImageLayout::UNDEFINED, ImageLayout::TRANSFER_SRC, false, false});
    data.images.push_back({FrameImageReference(color1), colorDesc, ImageLayout::UNDEFINED, ImageLayout::TRANSFER_SRC, false, false});
    FrameGraphImage depthImg;
    depthImg.transient  = true;
    depthImg.initial    = ImageLayout::UNDEFINED;
    depthImg.final      = ImageLayout::GENERAL;
    depthImg.descriptor = depthDesc;
    data.images.push_back(depthImg);

    // Pass 0: ClearImagePass initializes D32 depth to 0.5.
    ClearImagePass clearDepth;
    clearDepth.image = GraphImageHandle{kGraphId, 2};
    clearDepth.depth = 0.5f;
    data.passes.push_back(clearDepth);

    FrameBindingGroupData groupData;
    groupData.layoutOwner = shader;
    groupData.set         = 0;
    groupData.images.push_back({0, GraphImageHandle{kGraphId, 2}, {}, FrameImageBindingKind::SAMPLED});
    groupData.samplers.push_back({1, sampler});
    const auto group = std::make_shared<const FrameBindingGroup>(std::move(groupData));

    // Pass 1: read-only depth test + co-sampling the exact same D32 depth image.
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraphId, 0};
        pass.load  = LoadOp::CLEAR;
        pass.clear = ClearValue(0.0f, 0.0f, 0.0f, 1.0f);
        pass.depth = RasterDepthAttachment{GraphImageHandle{kGraphId, 2}, LoadOp::LOAD, StoreOp::STORE, 1.0f, {}, {}, true};
        RasterDraw draw;
        draw.shader              = shader;
        draw.command.vertexCount = 3;
        draw.depth               = {true, false, CompareOp::LESS};
        draw.groups[0]           = {group, {}, {{0, FrameAccessMode::READ}}};
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }

    // Pass 2: follow-up read-only pass (final use of transient depth -> dead-store elided) verifies Pass 1 preserved depth=0.5.
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraphId, 1};
        pass.load  = LoadOp::CLEAR;
        pass.clear = ClearValue(0.0f, 0.0f, 0.0f, 1.0f);
        pass.depth = RasterDepthAttachment{GraphImageHandle{kGraphId, 2}, LoadOp::LOAD, StoreOp::STORE, 1.0f, {}, {}, true};
        RasterDraw draw;
        draw.shader              = shader;
        draw.command.vertexCount = 3;
        draw.depth               = {true, false, CompareOp::LESS};
        draw.groups[0]           = {group, {}, {{0, FrameAccessMode::READ}}};
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }

    BufferImageCopyPass copy0;
    copy0.buffer                 = GraphBufferHandle{kGraphId, 0};
    copy0.image                  = GraphImageHandle{kGraphId, 0};
    copy0.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy0.region.imageExtent     = {kSize, kSize, 1};
    copy0.region.subRange.layers = 1;
    data.passes.push_back(copy0);

    BufferImageCopyPass copy1;
    copy1.buffer                 = GraphBufferHandle{kGraphId, 1};
    copy1.image                  = GraphImageHandle{kGraphId, 1};
    copy1.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy1.region.imageExtent     = {kSize, kSize, 1};
    copy1.region.subRange.layers = 1;
    data.passes.push_back(copy1);

    data.exports.push_back({GraphBufferHandle{kGraphId, 0}, 0, kBytes});
    data.exports.push_back({GraphBufferHandle{kGraphId, 1}, 0, kBytes});

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    if (const auto *error = std::get_if<FrameError>(&compiled))
        FAIL() << error->message;
    auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    for (const auto &rb : {rb0, rb1}) {
        auto *p = rb->Map();
        ASSERT_NE(p, nullptr);
        EXPECT_NEAR(p[0], 128, 2); // 0.5f depth sampled cleanly
        EXPECT_NEAR(p[1], 128, 2);
        EXPECT_NEAR(p[2], 128, 2);
        EXPECT_EQ(p[3], 255u);
        rb->UnMap();
    }
}

TEST_F(AuroraMetalTest, MergedSingleEncoderPreservesUnwrittenAttachmentWithWriteMaskNone)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    static const char *kMrtShader = R"(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 pos [[position]]; };
struct FsOut {
    float4 rt0 [[color(0)]];
    float4 rt1 [[color(1)]];
};
vertex VsOut VSMain(uint vid [[vertex_id]]) {
    float2 uv = float2((vid << 1) & 2, vid & 2);
    return VsOut{float4(uv * 2.0 - 1.0, 0.5, 1.0)};
}
fragment FsOut FSMain() {
    return FsOut{float4(0.2, 0.0, 0.0, 1.0), float4(0.0, 0.6, 0.0, 1.0)};
}
)";
    static const char *kSingleRtShader = R"(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 pos [[position]]; };
vertex VsOut VSMain(uint vid [[vertex_id]]) {
    float2 uv = float2((vid << 1) & 2, vid & 2);
    return VsOut{float4(uv * 2.0 - 1.0, 0.5, 1.0)};
}
fragment float4 FSMain() {
    return float4(0.3, 0.0, 0.0, 1.0);
}
)";

    const auto mrtShader    = MakeMetalFixtureShader(device, kMrtShader, {}, true);
    const auto singleShader = MakeMetalFixtureShader(device, kSingleRtShader, {}, true);
    ASSERT_TRUE(mrtShader && singleShader);

    constexpr uint64_t kBytes = kSize * kSize * 4;
    Image::Descriptor  colorDesc;
    colorDesc.format = PixelFormat::RGBA8_UNORM;
    colorDesc.extent = {kSize, kSize, 1};
    colorDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    Image::Descriptor depthDesc;
    depthDesc.format = PixelFormat::D32;
    depthDesc.extent = {kSize, kSize, 1};
    depthDesc.usage  = ImageUsageFlagBit::DEPTH_STENCIL;

    const ImagePtr  rt0(device->CreateImage(colorDesc));
    const ImagePtr  rt1(device->CreateImage(colorDesc));
    const BufferPtr rb0(device->CreateBuffer({kBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    const BufferPtr rb1(device->CreateBuffer({kBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(rt0 && rt1 && rb0 && rb1);

    FrameGraphData data;
    data.buffers.push_back({rb0, kBytes, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    data.buffers.push_back({rb1, kBytes, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    data.images.push_back({FrameImageReference(rt0), colorDesc, ImageLayout::UNDEFINED, ImageLayout::TRANSFER_SRC, false, false});
    data.images.push_back({FrameImageReference(rt1), colorDesc, ImageLayout::UNDEFINED, ImageLayout::TRANSFER_SRC, false, false});
    FrameGraphImage depthImg;
    depthImg.transient  = true;
    depthImg.initial    = ImageLayout::UNDEFINED;
    depthImg.final      = ImageLayout::GENERAL;
    depthImg.descriptor = depthDesc;
    data.images.push_back(depthImg);

    // Pass 0: writes RT0 + RT1 + transient depth.
    {
        FrameRasterPass pass;
        pass.colors = {
            RasterColorAttachment{GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE, ClearValue(0.f, 0.f, 0.f, 1.f)},
            RasterColorAttachment{GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE, ClearValue(0.f, 0.f, 0.f, 1.f)},
        };
        pass.depth = RasterDepthAttachment{GraphImageHandle{kGraphId, 2}, LoadOp::CLEAR, StoreOp::STORE, 1.0f};
        RasterDraw draw;
        draw.shader              = mrtShader;
        draw.command.vertexCount = 3;
        draw.depth               = {true, true, CompareOp::LESS};
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Pass 1: additive blend into RT0 only (1-output shader); merges into the same MTLRenderCommandEncoder
    // with MTLColorWriteMaskNone on slot 1 so RT1 is preserved untouched.
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraphId, 0};
        pass.load  = LoadOp::LOAD;
        pass.store = StoreOp::STORE;
        RasterDraw draw;
        draw.shader              = singleShader;
        draw.command.vertexCount = 3;
        draw.blend.blendEn       = true;
        draw.blend.srcColor      = BlendFactor::ONE;
        draw.blend.dstColor      = BlendFactor::ONE;
        draw.blend.srcAlpha      = BlendFactor::ONE;
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    for (uint32_t i = 0; i < 2; ++i) {
        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraphId, i};
        copy.image                  = GraphImageHandle{kGraphId, i};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
        data.exports.push_back({GraphBufferHandle{kGraphId, i}, 0, kBytes});
    }

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    if (const auto *error = std::get_if<FrameError>(&compiled))
        FAIL() << error->message;
    auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    {
        const auto &native = *static_cast<const MetalCompiledFrame *>(plan.get());
        uint32_t    rasterSteps = 0;
        for (const auto &step : native.encoder->steps) {
            if (const auto *r = std::get_if<MetalRasterStep>(&step)) {
                ++rasterSteps;
                EXPECT_EQ(r->colorCount, 2u);
                EXPECT_EQ(r->draws.size(), 2u);
                EXPECT_EQ(r->depthStore, StoreOp::DONT_CARE);
            }
        }
        EXPECT_EQ(rasterSteps, 1u);
    }
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));

    FrameCompletion done{};
    const auto      start = std::chrono::steady_clock::now();
    bool            got   = false;
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
        std::array<FrameCompletion, 1> batch{};
        if (context->PollCompleted(batch)) {
            done = batch[0];
            got  = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(got);
    ASSERT_EQ(done.status, FrameCompletionStatus::COMPLETE);
    EXPECT_EQ(done.telemetry.mergedRenderPasses, 1u);
    EXPECT_EQ(done.telemetry.mergedSubpasses, 2u);
    EXPECT_GE(done.telemetry.elidedStoreOps, 1u);

    auto *p0 = rb0->Map();
    ASSERT_NE(p0, nullptr);
    EXPECT_NEAR(p0[0], 128, 2); // 0.2 + 0.3 = 0.5
    EXPECT_NEAR(p0[1], 0, 2);
    EXPECT_NEAR(p0[2], 0, 2);
    EXPECT_EQ(p0[3], 255u);
    rb0->UnMap();

    auto *p1 = rb1->Map();
    ASSERT_NE(p1, nullptr);
    EXPECT_NEAR(p1[0], 0, 2);
    EXPECT_NEAR(p1[1], 153, 2); // 0.6 preserved via MTLColorWriteMaskNone!
    EXPECT_NEAR(p1[2], 0, 2);
    EXPECT_EQ(p1[3], 255u);
    rb1->UnMap();
}

TEST_F(AuroraMetalTest, TailMsaaResolveMergesIntoSingleMetalEncoderAndElidesMsaaStore)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    static const char *kRedMsaa = R"(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 pos [[position]]; };
vertex VsOut VSMain(uint vid [[vertex_id]]) {
    float2 uv = float2((vid << 1) & 2, vid & 2);
    return VsOut{float4(uv * 2.0 - 1.0, 0.0, 1.0)};
}
fragment float4 FSMain() { return float4(0.25, 0.0, 0.0, 1.0); }
)";
    static const char *kGreenMsaa = R"(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 pos [[position]]; };
vertex VsOut VSMain(uint vid [[vertex_id]]) {
    float2 uv = float2((vid << 1) & 2, vid & 2);
    return VsOut{float4(uv * 2.0 - 1.0, 0.0, 1.0)};
}
fragment float4 FSMain() { return float4(0.0, 0.5, 0.0, 1.0); }
)";

    const auto s0 = MakeMetalFixtureShader(device, kRedMsaa, {}, true);
    const auto s1 = MakeMetalFixtureShader(device, kGreenMsaa, {}, true);
    ASSERT_TRUE(s0 && s1);

    constexpr uint64_t kBytes = kSize * kSize * 4;
    Image::Descriptor  msaaDesc;
    msaaDesc.format  = PixelFormat::RGBA8_UNORM;
    msaaDesc.extent  = {kSize, kSize, 1};
    msaaDesc.samples = SampleCount::X4;
    msaaDesc.usage   = ImageUsageFlagBit::RENDER_TARGET;

    Image::Descriptor resDesc = msaaDesc;
    resDesc.samples           = SampleCount::X1;
    resDesc.usage             = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;

    const BufferPtr rb(device->CreateBuffer({kBytes, BufferUsageFlagBit::TRANSFER_DST, MemoryType::CPU_TO_GPU}));
    ASSERT_TRUE(rb);

    FrameGraphData data;
    data.buffers.push_back({rb, kBytes, CopyBufferState::COMMON, CopyBufferState::HOST_READ, false});
    FrameGraphImage msaaImg;
    msaaImg.transient  = true;
    msaaImg.initial    = ImageLayout::UNDEFINED;
    msaaImg.final      = ImageLayout::GENERAL;
    msaaImg.descriptor = msaaDesc;
    data.images.push_back(msaaImg);
    FrameGraphImage resImg;
    resImg.transient  = true;
    resImg.initial    = ImageLayout::UNDEFINED;
    resImg.final      = ImageLayout::GENERAL;
    resImg.descriptor = resDesc;
    data.images.push_back(resImg);

    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraphId, 0};
        pass.load  = LoadOp::CLEAR;
        pass.store = StoreOp::STORE;
        RasterDraw draw;
        draw.shader              = s0;
        draw.command.vertexCount = 3;
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    {
        FrameRasterPass       pass;
        RasterColorAttachment att{GraphImageHandle{kGraphId, 0}, LoadOp::LOAD, StoreOp::STORE, ClearValue{}};
        att.resolve = RasterColorResolve{GraphImageHandle{kGraphId, 1}, {}};
        pass.colors = {att};
        RasterDraw draw;
        draw.shader              = s1;
        draw.command.vertexCount = 3;
        draw.blend.blendEn       = true;
        draw.blend.srcColor      = BlendFactor::ONE;
        draw.blend.dstColor      = BlendFactor::ONE;
        draw.blend.srcAlpha      = BlendFactor::ONE;
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    {
        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraphId, 0};
        copy.image                  = GraphImageHandle{kGraphId, 1};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
        data.exports.push_back({GraphBufferHandle{kGraphId, 0}, 0, kBytes});
    }

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto compiled = context->Compile(std::get<DeviceFrameLease>(begun), std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    if (const auto *error = std::get_if<FrameError>(&compiled))
        FAIL() << error->message;
    auto plan = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
    {
        const auto &native = *static_cast<const MetalCompiledFrame *>(plan.get());
        EXPECT_EQ(native.mergedRenderPasses, 1u);
        EXPECT_EQ(native.mergedSubpasses, 2u);
        EXPECT_GE(native.elidedStoreOps, 1u);
        const auto &raster = std::get<MetalRasterStep>(native.encoder->steps[0]);
        EXPECT_EQ(raster.colors[0].store, StoreOp::DONT_CARE); // MTLStoreActionMultisampleResolve
        EXPECT_NE(raster.resolves.colors[0], nullptr);
    }
    auto dispatched = context->Dispatch(plan);
    ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
    auto collected = context->TryCollect(std::get<EncodingTicket>(dispatched));
    ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
    auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
    ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
    ASSERT_TRUE(WaitForCompletion(*context));

    auto *p = rb->Map();
    ASSERT_NE(p, nullptr);
    EXPECT_NEAR(p[0], 64, 2);  // 0.25
    EXPECT_NEAR(p[1], 128, 2); // 0.50
    EXPECT_NEAR(p[2], 0, 2);
    EXPECT_EQ(p[3], 255u);
    rb->UnMap();
}

TEST_F(AuroraMetalTest, InputAttachmentsAndColorLocalReadGateOnAppleGpuCapability)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);
    const bool isAppleGpu = device->GetFeature().framebufferFetch;
    EXPECT_EQ(device->GetCapability().supportsMemoryless, isAppleGpu);
    EXPECT_EQ(device->GetCapability().supportsTileLocalRead, isAppleGpu);
    EXPECT_FALSE(device->GetCapability().supportsDepthTileLocalRead);
    EXPECT_TRUE(device->GetCapability().tileLocalReadRequiresAlignedSlots);
    if (isAppleGpu)
        EXPECT_GE(device->GetCapability().maxTileColorBytesPerPixel, 32u);
    else
        EXPECT_EQ(device->GetCapability().maxTileColorBytesPerPixel, 0u);

    Image::Descriptor rtDesc;
    rtDesc.format = PixelFormat::RGBA8_UNORM;
    rtDesc.extent = {kSize, kSize, 1};
    rtDesc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::INPUT_ATTACHMENT;
    const ImagePtr rt(device->CreateImage(rtDesc));
    ASSERT_TRUE(rt);

    FrameGraphData data;
    data.images.push_back({FrameImageReference(rt), rtDesc, ImageLayout::UNDEFINED, ImageLayout::COLOR_ATTACHMENT, false, false});
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraphId, 0};
        pass.load  = LoadOp::CLEAR;
        pass.store = StoreOp::STORE;
        data.passes.push_back(std::move(pass));
    }
    {
        FrameRasterPass pass;
        pass.color            = GraphImageHandle{kGraphId, 0};
        pass.load             = LoadOp::LOAD;
        pass.store            = StoreOp::STORE;
        pass.inputAttachments = {RasterInputAttachment{0, GraphImageHandle{kGraphId, 0}, {}}};
        pass.sideEffect       = true;
        data.passes.push_back(std::move(pass));
    }

    std::unique_ptr<DeviceFrameContext> context(device->CreateFrameContext({1, 1, 1}));
    ASSERT_TRUE(context);
    auto begun = context->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    auto lease    = std::get<DeviceFrameLease>(begun);
    auto compiled = context->Compile(lease, std::make_shared<const FrozenFrameGraph>(kGraphId, std::move(data)));
    if (!isAppleGpu) {
        ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
        EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::UNSUPPORTED);
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    } else {
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    }
}
#endif
