#include "MetalFrameContextTestSupport.h"
#if defined(SKY_PLATFORM_MACOS) || defined(SKY_PLATFORM_IOS)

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
        std::get<std::unique_ptr<BackendCompiledFrame>>(compiled).reset();
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
    }
}
#endif

