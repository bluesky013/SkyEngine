//
// Slang -> SPIRV -> RHI shader object creation (Vulkan).
//

#include "SlangBackendTestCommon.h"
#include <aurora/rdg/FrameBindings.h>
#include <cmath>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::test;

TEST_F(AuroraVulkanTest, SlangToRhiShaderObjects)
{
    RunSlangToRhiPipelineTest(GetDevice(), ShaderTarget::SPIRV);
}

TEST_F(AuroraVulkanTest, SlangToRhiComputePipeline)
{
    RunSlangToRhiComputePipelineTest(GetDevice(), ShaderTarget::SPIRV);
}

TEST_F(AuroraVulkanTest, SlangToRhiSpecializedComputePipeline)
{
    const char *source = R"(
#ifndef NUM_LIGHTS
#define NUM_LIGHTS 4
#endif

[SpecializationConstant]
[[vk::constant_id(0)]]
const int kNumLights = NUM_LIGHTS;

[shader("compute")]
[numthreads(1, 1, 1)]
void mainCS(uint3 tid : SV_DispatchThreadID)
{
    float4 v = float4(float(kNumLights), 0.0, 0.0, 1.0);
}
)";

    ShaderCompilerSlang compiler;
    ShaderCompileDesc   csDesc{};
    ShaderVariantSchema schema;
    schema.sources = {{Name("shader"), 0, 5}};
    schema.entries = {{Name("NUM_LIGHTS"), Name("shader"), 0, 5, 4}};
    schema.entries[0].type = ShaderVariantType::INT32;
    schema.entries[0].symbol = Name("kNumLights");
    schema.totalBits = 5;
    csDesc.schema = &schema;
    csDesc.source = source;
    csDesc.entry  = "mainCS";
    csDesc.stage  = ShaderStageFlagBit::CS;
    csDesc.target = ShaderTarget::SPIRV;
    ShaderCompileResult csResult{};
    ASSERT_TRUE(compiler.Compile(csDesc, csResult)) << csResult.errorInfo;

    CounterPtr<ShaderFunction> cs(GetDevice()->CreateShaderFunction(MakeShaderFuncDesc(ShaderStageFlagBit::CS, csResult)));
    ASSERT_NE(cs.Get(), nullptr);

    ShaderSpecialization spec;
    spec.entries.push_back({0, 8, ShaderStageFlagBit::CS, ShaderVariantType::INT32, "NUM_LIGHTS"});

    Shader::Descriptor shaderDesc{};
    shaderDesc.cs             = cs.Get();
    shaderDesc.specialization = &spec;
    CounterPtr<Shader> shader(GetDevice()->CreateShader(shaderDesc));
    ASSERT_NE(shader.Get(), nullptr);

    ComputePipeline::Descriptor psDesc{};
    psDesc.cs = shader.Get();
    CounterPtr<ComputePipeline> pipeline(GetDevice()->CreatePipelineState(psDesc));
    ASSERT_NE(pipeline.Get(), nullptr);
}

TEST_F(AuroraVulkanTest, StageVariantValuesRemainIndependentOnGpu)
{
    RunStageVariantReadback(GetDevice(), ShaderTarget::SPIRV);
}

namespace {
    ShaderPtr CompileVulkanSlangGraphics(Device *device, const char *vsSrc, const char *fsSrc)
    {
        ShaderCompilerSlang compiler;
        ShaderCompileDesc   vsDesc{};
        vsDesc.source = vsSrc;
        vsDesc.entry  = "mainVS";
        vsDesc.stage  = ShaderStageFlagBit::VS;
        vsDesc.target = ShaderTarget::SPIRV;
        ShaderCompileResult vsOut{};
        if (!compiler.Compile(vsDesc, vsOut)) {
            ADD_FAILURE() << "VS compile failed: " << vsOut.errorInfo;
            return {};
        }

        ShaderCompileDesc fsDesc{};
        fsDesc.source = fsSrc;
        fsDesc.entry  = "mainFS";
        fsDesc.stage  = ShaderStageFlagBit::FS;
        fsDesc.target = ShaderTarget::SPIRV;
        ShaderCompileResult fsOut{};
        if (!compiler.Compile(fsDesc, fsOut)) {
            ADD_FAILURE() << "FS compile failed: " << fsOut.errorInfo;
            return {};
        }

        CounterPtr<ShaderFunction> vs(device->CreateShaderFunction(MakeShaderFuncDesc(ShaderStageFlagBit::VS, vsOut)));
        CounterPtr<ShaderFunction> fs(device->CreateShaderFunction(MakeShaderFuncDesc(ShaderStageFlagBit::FS, fsOut)));
        if (!vs || !fs)
            return {};

        ShaderReflection merged;
        std::string      error;
        if (!MergeShaderReflections(vs->GetArtifact()->reflection, merged, error) ||
            !MergeShaderReflections(fs->GetArtifact()->reflection, merged, error)) {
            ADD_FAILURE() << "MergeShaderReflections failed: " << error;
            return {};
        }
        Shader::Descriptor shaderDesc{};
        shaderDesc.vs         = vs.Get();
        shaderDesc.ps         = fs.Get();
        shaderDesc.reflection = &merged;
        return ShaderPtr(device->CreateShader(shaderDesc));
    }

    ShaderPtr CompileVulkanSlangCompute(Device *device, const char *csSrc)
    {
        ShaderCompilerSlang compiler;
        ShaderCompileDesc   csDesc{};
        csDesc.source = csSrc;
        csDesc.entry  = "mainCS";
        csDesc.stage  = ShaderStageFlagBit::CS;
        csDesc.target = ShaderTarget::SPIRV;
        ShaderCompileResult csOut{};
        if (!compiler.Compile(csDesc, csOut)) {
            ADD_FAILURE() << "CS compile failed: " << csOut.errorInfo;
            return {};
        }
        CounterPtr<ShaderFunction> cs(device->CreateShaderFunction(MakeShaderFuncDesc(ShaderStageFlagBit::CS, csOut)));
        if (!cs)
            return {};
        Shader::Descriptor shaderDesc{};
        shaderDesc.cs = cs.Get();
        return ShaderPtr(device->CreateShader(shaderDesc));
    }

    FrameGraphBuffer MakeImportedBuffer(const BufferPtr &buf, uint64_t size, CopyBufferState finalState)
    {
        FrameGraphBuffer b;
        b.buffer  = buf;
        b.size    = size;
        b.initial = CopyBufferState::COMMON;
        b.final   = finalState;
        return b;
    }

    FrameGraphImage MakeTransientImage(const Image::Descriptor &desc)
    {
        FrameGraphImage img;
        img.descriptor = desc;
        img.initial    = ImageLayout::UNDEFINED;
        img.final      = ImageLayout::GENERAL;
        img.transient  = true;
        return img;
    }

    FrameCompletion ExecuteGraphAndCollect(DeviceFrameContext &ctx, const std::shared_ptr<const FrozenFrameGraph> &graph)
    {
        auto lease = ctx.TryBeginSlot();
        if (!std::holds_alternative<DeviceFrameLease>(lease)) {
            ADD_FAILURE() << "TryBeginSlot failed";
            return {};
        }
        auto compiled = ctx.Compile(std::get<DeviceFrameLease>(lease), graph);
        if (const auto *err = std::get_if<FrameError>(&compiled)) {
            ADD_FAILURE() << "Compile failed: code=" << static_cast<int>(err->code) << " msg=" << err->message;
            ctx.DiscardUnsubmitted(std::get<DeviceFrameLease>(lease));
            return {};
        }
        auto plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
        auto dispatched = ctx.Dispatch(plan);
        if (const auto *err = std::get_if<FrameError>(&dispatched)) {
            ADD_FAILURE() << "Dispatch failed: " << err->message;
            return {};
        }
        const auto ticket = std::get<EncodingTicket>(dispatched);
        std::unique_ptr<RecordedFrame> recorded;
        const auto                     start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
            auto collected = ctx.TryCollect(ticket);
            if (auto *rec = std::get_if<std::unique_ptr<RecordedFrame>>(&collected)) {
                recorded = std::move(*rec);
                break;
            }
            if (const auto *err = std::get_if<FrameError>(&collected)) {
                ADD_FAILURE() << "TryCollect failed: " << err->message;
                return {};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!recorded) {
            ADD_FAILURE() << "TryCollect timed out";
            return {};
        }
        auto submitted = ctx.Submit(recorded);
        if (!std::holds_alternative<SubmissionAccepted>(submitted)) {
            ADD_FAILURE() << "Submit failed";
            return {};
        }
        std::array<FrameCompletion, 1> completed{};
        const auto                     waitStart = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - waitStart < std::chrono::seconds(5)) {
            if (ctx.PollCompleted(completed))
                return completed[0];
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ADD_FAILURE() << "PollCompleted timed out";
        return {};
    }

    class VulkanTbdrSubpassTest : public ::testing::TestWithParam<bool> {
    protected:
        void SetUp() override
        {
            Instance::Descriptor desc{};
            desc.appName                 = "AuroraTbdrTest";
            desc.engineName              = "SkyEngine";
            desc.enableDebugLayer        = true;
            desc.api                     = API::VULKAN;
            desc.vulkan.dynamicRendering = GetParam();
            auto acquired                = Instance::Get()->Acquire(desc);
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<Instance::DeviceSession>>(acquired));
            session = std::move(std::get<std::unique_ptr<Instance::DeviceSession>>(acquired));
            device  = session->GetDevice();
            ASSERT_NE(device, nullptr);
            if (GetParam() && !device->GetCapability().supportsDynamicRenderingLocalRead) {
                GTEST_SKIP() << "GPU does not advertise VK_KHR_dynamic_rendering_local_read";
            }
            DeviceFrameContextInitInfo ctxInfo{};
            ctxInfo.inflightNum          = 2;
            ctxInfo.parallelNum          = 1;
            ctxInfo.deviceEpoch          = session->GetEpoch();
            ctxInfo.maxRecordingsPerSlot = 8;
            ctx.reset(device->CreateFrameContext(ctxInfo));
            ASSERT_NE(ctx.get(), nullptr);
        }

        void TearDown() override
        {
            ctx.reset();
            session.reset();
            device = nullptr;
        }

        std::unique_ptr<Instance::DeviceSession> session;
        Device                                  *device = nullptr;
        std::unique_ptr<DeviceFrameContext>      ctx;
    };
} // namespace

TEST_P(VulkanTbdrSubpassTest, DeferredSubpassInputWithClusteringAndDeadStoreElision)
{
    constexpr uint32_t kSize  = 8;
    constexpr uint64_t kGraph = 101;
    const char *kGbufFs = R"(
struct GOut {
    float4 albedo : SV_Target0;
    float4 normal : SV_Target1;
};
[shader("fragment")]
GOut mainFS()
{
    GOut o;
    o.albedo = float4(0.2, 0.4, 0.0, 1.0);
    o.normal = float4(0.6, 0.2, 0.5, 1.0);
    return o;
}
)";
    const char *kLightFs = R"(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };

[AuroraResource(0, 0, "tbdr/deferred")]
[[vk::binding(0, 0)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gAlbedo;
[AuroraResource(0, 1, "tbdr/deferred")]
[[vk::binding(1, 0)]] [[vk::input_attachment_index(1)]] SubpassInput<float4> gNormal;

[shader("fragment")]
float4 mainFS() : SV_Target0
{
    float4 a = gAlbedo.SubpassLoad();
    float4 n = gNormal.SubpassLoad();
    return float4(a.rgb + n.rgb, 1.0);
}
)";
    const char *kComputeCs = R"(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };

[AuroraResource(0, 0, "tbdr/compute")]
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> gOut;

[shader("compute")]
[numthreads(1, 1, 1)]
void mainCS(uint3 tid : SV_DispatchThreadID)
{
    gOut[0] = 0x13579BDFu;
}
)";

    auto gbufShader  = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kGbufFs);
    auto lightShader = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kLightFs);
    auto compShader  = CompileVulkanSlangCompute(device, kComputeCs);
    ASSERT_TRUE(gbufShader && lightShader && compShader);

    Buffer::Descriptor rbDesc{};
    rbDesc.size   = kSize * kSize * 4;
    rbDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    rbDesc.memory = MemoryType::GPU_TO_CPU;
    CounterPtr<Buffer> pixelReadback(device->CreateBuffer(rbDesc));

    Buffer::Descriptor compDesc{};
    compDesc.size   = 16;
    compDesc.usage  = BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_SRC;
    compDesc.memory = MemoryType::GPU_TO_CPU;
    CounterPtr<Buffer> compBuf(device->CreateBuffer(compDesc));
    ASSERT_TRUE(pixelReadback && compBuf);

    Image::Descriptor colorDesc{};
    colorDesc.imageType   = ImageType::IMAGE_2D;
    colorDesc.format      = PixelFormat::RGBA8_UNORM;
    colorDesc.extent      = {kSize, kSize, 1};
    colorDesc.mipLevels   = 1;
    colorDesc.arrayLayers = 1;
    colorDesc.samples     = SampleCount::X1;
    colorDesc.usage       = ImageUsageFlagBit::RENDER_TARGET;
    colorDesc.memory      = MemoryType::GPU_ONLY;

    Image::Descriptor depthDesc = colorDesc;
    depthDesc.format            = PixelFormat::D32;
    depthDesc.usage             = ImageUsageFlagBit::DEPTH_STENCIL;

    Image::Descriptor sceneDesc = colorDesc;
    sceneDesc.usage             = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;

    FrameGraphData data;
    // Buffers: 0 = pixelReadback, 1 = compBuf
    data.buffers.push_back(MakeImportedBuffer(pixelReadback, rbDesc.size, CopyBufferState::HOST_READ));
    data.buffers.push_back(MakeImportedBuffer(compBuf, compDesc.size, CopyBufferState::HOST_READ));
    // Images: 0 = albedo (transient), 1 = normal (transient), 2 = depth (transient), 3 = sceneColor (transient)
    data.images.push_back(MakeTransientImage(colorDesc));
    data.images.push_back(MakeTransientImage(colorDesc));
    data.images.push_back(MakeTransientImage(depthDesc));
    data.images.push_back(MakeTransientImage(sceneDesc));

    // Pass 0: GBuffer (writes albedo, normal, depth)
    {
        FrameRasterPass pass;
        pass.colors = {
            RasterColorAttachment{GraphImageHandle{kGraph, 0}, LoadOp::CLEAR, StoreOp::STORE, ClearValue{0.f, 0.f, 0.f, 1.f}},
            RasterColorAttachment{GraphImageHandle{kGraph, 1}, LoadOp::CLEAR, StoreOp::STORE, ClearValue{0.f, 0.f, 0.f, 1.f}},
        };
        RasterDepthAttachment depth;
        depth.image = GraphImageHandle{kGraph, 2};
        depth.load  = LoadOp::CLEAR;
        depth.store = StoreOp::STORE;
        depth.clear = 1.f;
        pass.depth  = depth;
        pass.draws.push_back({gbufShader, {}, {3, 1, 0, 0}, {}});
        data.passes.push_back(std::move(pass));
    }
    // Pass 1: Independent Compute (planner clusters GBuffer + Lighting together before/after compute)
    {
        FrameComputePass comp;
        comp.shader   = compShader;
        comp.dispatch = CmdDispatch{1, 1, 1};
        ComputeBindingDraft draft;
        draft.buffers.push_back({0, 0, {GraphBufferHandle{kGraph, 1}, 0, 16}, 0, FrameAccessMode::WRITE, FrameBufferBindingKind::STORAGE,
                                 ShaderResourceAccess::READ_WRITE, ShaderBufferKind::STRUCTURED, 4});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(comp, std::move(draft))));
        data.passes.push_back(std::move(comp));
    }
    // Pass 2: Deferred Lighting (reads albedo & normal as SubpassInput, depth readOnly, writes sceneColor)
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraph, 3};
        pass.load  = LoadOp::CLEAR;
        pass.store = StoreOp::STORE;
        RasterDepthAttachment depth;
        depth.image    = GraphImageHandle{kGraph, 2};
        depth.load     = LoadOp::LOAD;
        depth.store    = StoreOp::STORE;
        depth.readOnly = true;
        pass.depth     = depth;
        pass.inputAttachments = {
            RasterInputAttachment{0, GraphImageHandle{kGraph, 0}, {}},
            RasterInputAttachment{1, GraphImageHandle{kGraph, 1}, {}},
        };
        RasterDraw draw{lightShader, {}, {3, 1, 0, 0}, {}};
        RasterBindingDraft draft;
        draft.inputAttachments = {
            {0, 0, GraphImageHandle{kGraph, 0}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}},
            {0, 1, GraphImageHandle{kGraph, 1}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}},
        };
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Pass 3: Readback sceneColor
    {
        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraph, 0};
        copy.image                  = GraphImageHandle{kGraph, 3};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
    }
    data.exports.push_back({GraphBufferHandle{kGraph, 0}, 0, rbDesc.size});
    data.exports.push_back({GraphBufferHandle{kGraph, 1}, 0, 16});

    auto graph = std::make_shared<const FrozenFrameGraph>(kGraph, std::move(data));
    auto done  = ExecuteGraphAndCollect(*ctx, graph);
    ASSERT_EQ(done.status, FrameCompletionStatus::COMPLETE);
    EXPECT_EQ(done.telemetry.mergedRenderPasses, 1u);
    EXPECT_EQ(done.telemetry.mergedSubpasses, 2u);
    EXPECT_GE(done.telemetry.elidedStoreOps, 2u);

    const auto *px = pixelReadback->Map();
    ASSERT_NE(px, nullptr);
    EXPECT_NEAR(px[0], 204, 2); // 0.2 + 0.6 = 0.8
    EXPECT_NEAR(px[1], 153, 2); // 0.4 + 0.2 = 0.6
    EXPECT_NEAR(px[2], 128, 2); // 0.0 + 0.5 = 0.5
    EXPECT_EQ(px[3], 255);
    pixelReadback->UnMap();

    const auto *compOut = reinterpret_cast<const uint32_t *>(compBuf->Map());
    ASSERT_NE(compOut, nullptr);
    EXPECT_EQ(compOut[0], 0x13579BDFu);
    compBuf->UnMap();
}

TEST_P(VulkanTbdrSubpassTest, InPlaceColorLocalReadProgrammableBlend)
{
    constexpr uint32_t kSize  = 8;
    constexpr uint64_t kGraph = 102;
    const char *kBlendFs = R"(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };

[AuroraResource(0, 0, "tbdr/rmw")]
[[vk::binding(0, 0)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gPrev;

[shader("fragment")]
float4 mainFS() : SV_Target0
{
    float4 p = gPrev.SubpassLoad();
    return float4(p.r, 0.5, p.r + 0.5, 1.0);
}
)";
    auto blendShader = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kBlendFs);
    ASSERT_TRUE(blendShader);

    Buffer::Descriptor rbDesc{};
    rbDesc.size   = kSize * kSize * 4;
    rbDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    rbDesc.memory = MemoryType::GPU_TO_CPU;
    CounterPtr<Buffer> pixelReadback(device->CreateBuffer(rbDesc));

    Image::Descriptor rtDesc{};
    rtDesc.imageType   = ImageType::IMAGE_2D;
    rtDesc.format      = PixelFormat::RGBA8_UNORM;
    rtDesc.extent      = {kSize, kSize, 1};
    rtDesc.mipLevels   = 1;
    rtDesc.arrayLayers = 1;
    rtDesc.samples     = SampleCount::X1;
    rtDesc.usage       = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    rtDesc.memory      = MemoryType::GPU_ONLY;

    FrameGraphData data;
    data.buffers.push_back(MakeImportedBuffer(pixelReadback, rbDesc.size, CopyBufferState::HOST_READ));
    data.images.push_back(MakeTransientImage(rtDesc));

    // Pass 0: Clear RT0 to (0.25, 0, 0, 1)
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraph, 0};
        pass.load  = LoadOp::CLEAR;
        pass.store = StoreOp::STORE;
        pass.clear = ClearValue{0.25f, 0.0f, 0.0f, 1.0f};
        data.passes.push_back(std::move(pass));
    }
    // Pass 1: In-place Fetch+Append RMW on RT0
    {
        FrameRasterPass pass;
        pass.color            = GraphImageHandle{kGraph, 0};
        pass.load             = LoadOp::LOAD;
        pass.store            = StoreOp::STORE;
        pass.inputAttachments = {RasterInputAttachment{0, GraphImageHandle{kGraph, 0}, {}}};
        EXPECT_TRUE(HasColorLocalRead(pass));
        RasterDraw draw{blendShader, {}, {3, 1, 0, 0}, {}};
        RasterBindingDraft draft;
        draft.inputAttachments = {{0, 0, GraphImageHandle{kGraph, 0}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}}};
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Pass 2: Readback
    {
        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraph, 0};
        copy.image                  = GraphImageHandle{kGraph, 0};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
    }
    data.exports.push_back({GraphBufferHandle{kGraph, 0}, 0, rbDesc.size});

    auto graph = std::make_shared<const FrozenFrameGraph>(kGraph, std::move(data));
    auto done  = ExecuteGraphAndCollect(*ctx, graph);
    ASSERT_EQ(done.status, FrameCompletionStatus::COMPLETE);
    EXPECT_EQ(done.telemetry.mergedRenderPasses, 1u);
    EXPECT_EQ(done.telemetry.mergedSubpasses, 2u);

    const auto *px = pixelReadback->Map();
    ASSERT_NE(px, nullptr);
    EXPECT_NEAR(px[0], 64, 2);  // 0.25
    EXPECT_NEAR(px[1], 128, 2); // 0.50
    EXPECT_NEAR(px[2], 191, 2); // 0.75
    EXPECT_EQ(px[3], 255);
    pixelReadback->UnMap();
}

TEST_P(VulkanTbdrSubpassTest, ThreeSubpassPreserveAndMultiInputAttachment)
{
    constexpr uint32_t kSize  = 8;
    constexpr uint64_t kGraph = 103;
    const char *kPass0Fs = R"(
struct Out {
    float4 rt0 : SV_Target0;
    float4 rt1 : SV_Target1;
    float4 rt2 : SV_Target2;
};
[shader("fragment")]
Out mainFS()
{
    Out o;
    o.rt0 = float4(0.2, 0.0, 0.0, 1.0);
    o.rt1 = float4(0.0, 0.4, 0.0, 1.0);
    o.rt2 = float4(0.0, 0.0, 0.6, 1.0);
    return o;
}
)";
    const char *kPass1Fs = R"(
[shader("fragment")]
float4 mainFS() : SV_Target0
{
    return float4(0.3, 0.0, 0.0, 1.0);
}
)";
    const char *kPass2Fs = R"(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };

[AuroraResource(0, 0, "tbdr/preserve")]
[[vk::binding(0, 0)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gRt0;
[AuroraResource(0, 1, "tbdr/preserve")]
[[vk::binding(1, 0)]] [[vk::input_attachment_index(1)]] SubpassInput<float4> gRt1;
[AuroraResource(0, 2, "tbdr/preserve")]
[[vk::binding(2, 0)]] [[vk::input_attachment_index(2)]] SubpassInput<float4> gRt2;

[shader("fragment")]
float4 mainFS() : SV_Target0
{
    float r = gRt0.SubpassLoad().r;
    float g = gRt1.SubpassLoad().g;
    float b = gRt2.SubpassLoad().b;
    return float4(r, g, b, 1.0);
}
)";

    auto s0 = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kPass0Fs);
    auto s1 = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kPass1Fs);
    auto s2 = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kPass2Fs);
    ASSERT_TRUE(s0 && s1 && s2);

    Buffer::Descriptor rbDesc{};
    rbDesc.size   = kSize * kSize * 4;
    rbDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    rbDesc.memory = MemoryType::GPU_TO_CPU;
    CounterPtr<Buffer> pixelReadback(device->CreateBuffer(rbDesc));

    Image::Descriptor rtDesc{};
    rtDesc.imageType   = ImageType::IMAGE_2D;
    rtDesc.format      = PixelFormat::RGBA8_UNORM;
    rtDesc.extent      = {kSize, kSize, 1};
    rtDesc.mipLevels   = 1;
    rtDesc.arrayLayers = 1;
    rtDesc.samples     = SampleCount::X1;
    rtDesc.usage       = ImageUsageFlagBit::RENDER_TARGET;
    rtDesc.memory      = MemoryType::GPU_ONLY;

    Image::Descriptor outDesc = rtDesc;
    outDesc.usage             = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;

    FrameGraphData data;
    data.buffers.push_back(MakeImportedBuffer(pixelReadback, rbDesc.size, CopyBufferState::HOST_READ));
    // Images: 0 = rt0, 1 = rt1, 2 = rt2, 3 = sceneOut
    data.images.push_back(MakeTransientImage(rtDesc));
    data.images.push_back(MakeTransientImage(rtDesc));
    data.images.push_back(MakeTransientImage(rtDesc));
    data.images.push_back(MakeTransientImage(outDesc));

    // Pass 0: writes rt0, rt1, rt2
    {
        FrameRasterPass pass;
        pass.colors = {
            RasterColorAttachment{GraphImageHandle{kGraph, 0}, LoadOp::CLEAR, StoreOp::STORE, ClearValue{0.f, 0.f, 0.f, 1.f}},
            RasterColorAttachment{GraphImageHandle{kGraph, 1}, LoadOp::CLEAR, StoreOp::STORE, ClearValue{0.f, 0.f, 0.f, 1.f}},
            RasterColorAttachment{GraphImageHandle{kGraph, 2}, LoadOp::CLEAR, StoreOp::STORE, ClearValue{0.f, 0.f, 0.f, 1.f}},
        };
        pass.draws.push_back({s0, {}, {3, 1, 0, 0}, {}});
        data.passes.push_back(std::move(pass));
    }
    // Pass 1: updates rt0 only (rt1 and rt2 are preserved untouched across subpass 1!)
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraph, 0};
        pass.load  = LoadOp::LOAD;
        pass.store = StoreOp::STORE;
        pass.draws.push_back({s1, {}, {3, 1, 0, 0}, {}});
        data.passes.push_back(std::move(pass));
    }
    // Pass 2: reads rt0 (0), rt1 (1), rt2 (2) as SubpassInput and writes sceneOut
    {
        FrameRasterPass pass;
        pass.color            = GraphImageHandle{kGraph, 3};
        pass.load             = LoadOp::CLEAR;
        pass.store            = StoreOp::STORE;
        pass.inputAttachments = {
            RasterInputAttachment{0, GraphImageHandle{kGraph, 0}, {}},
            RasterInputAttachment{1, GraphImageHandle{kGraph, 1}, {}},
            RasterInputAttachment{2, GraphImageHandle{kGraph, 2}, {}},
        };
        RasterDraw draw{s2, {}, {3, 1, 0, 0}, {}};
        RasterBindingDraft draft;
        draft.inputAttachments = {
            {0, 0, GraphImageHandle{kGraph, 0}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}},
            {0, 1, GraphImageHandle{kGraph, 1}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}},
            {0, 2, GraphImageHandle{kGraph, 2}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}},
        };
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Pass 3: Readback sceneOut
    {
        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraph, 0};
        copy.image                  = GraphImageHandle{kGraph, 3};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
    }
    data.exports.push_back({GraphBufferHandle{kGraph, 0}, 0, rbDesc.size});

    auto graph = std::make_shared<const FrozenFrameGraph>(kGraph, std::move(data));
    auto done  = ExecuteGraphAndCollect(*ctx, graph);
    ASSERT_EQ(done.status, FrameCompletionStatus::COMPLETE);
    EXPECT_EQ(done.telemetry.mergedRenderPasses, 1u);
    EXPECT_EQ(done.telemetry.mergedSubpasses, 3u);
    EXPECT_GE(done.telemetry.elidedStoreOps, 3u);

    const auto *px = pixelReadback->Map();
    ASSERT_NE(px, nullptr);
    EXPECT_NEAR(px[0], 77, 2);  // rt0 updated in subpass 1 -> 0.3
    EXPECT_NEAR(px[1], 102, 2); // rt1 preserved across subpass 1 -> 0.4
    EXPECT_NEAR(px[2], 153, 2); // rt2 preserved across subpass 1 -> 0.6
    EXPECT_EQ(px[3], 255);
    pixelReadback->UnMap();
}

TEST_P(VulkanTbdrSubpassTest, DepthInputAttachmentSubpassRead)
{
    constexpr uint32_t kSize  = 8;
    constexpr uint64_t kGraph = 105;
    const char *kDepthVs = R"(
struct VSOut { float4 pos : SV_Position; };
[shader("vertex")]
VSOut mainVS(uint vid : SV_VertexID)
{
    float2 uv = float2((vid << 1) & 2, vid & 2);
    VSOut o;
    o.pos = float4(uv * 2.0 - 1.0, 0.5, 1.0);
    return o;
}
)";
    const char *kDepthWriteFs = R"(
[shader("fragment")]
float4 mainFS() : SV_Target0 { return float4(0.1, 0.2, 0.3, 1.0); }
)";
    const char *kDepthReadFs = R"(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };

[AuroraResource(0, 0, "tbdr/depth")]
[[vk::binding(0, 0)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gDepth;

[shader("fragment")]
float4 mainFS() : SV_Target0
{
    float d = gDepth.SubpassLoad().x;
    return float4(d, 0.25, 0.75, 1.0);
}
)";

    auto s0 = CompileVulkanSlangGraphics(device, kDepthVs, kDepthWriteFs);
    auto s1 = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kDepthReadFs);
    ASSERT_TRUE(s0 && s1);

    Buffer::Descriptor rbDesc{};
    rbDesc.size   = kSize * kSize * 4;
    rbDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    rbDesc.memory = MemoryType::GPU_TO_CPU;
    CounterPtr<Buffer> pixelReadback(device->CreateBuffer(rbDesc));

    Image::Descriptor rtDesc{};
    rtDesc.imageType   = ImageType::IMAGE_2D;
    rtDesc.format      = PixelFormat::RGBA8_UNORM;
    rtDesc.extent      = {kSize, kSize, 1};
    rtDesc.mipLevels   = 1;
    rtDesc.arrayLayers = 1;
    rtDesc.samples     = SampleCount::X1;
    rtDesc.usage       = ImageUsageFlagBit::RENDER_TARGET;
    rtDesc.memory      = MemoryType::GPU_ONLY;

    Image::Descriptor depthDesc = rtDesc;
    depthDesc.format            = PixelFormat::D32;
    depthDesc.usage             = ImageUsageFlagBit::DEPTH_STENCIL;

    Image::Descriptor outDesc = rtDesc;
    outDesc.usage             = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;

    FrameGraphData data;
    data.buffers.push_back(MakeImportedBuffer(pixelReadback, rbDesc.size, CopyBufferState::HOST_READ));
    data.images.push_back(MakeTransientImage(rtDesc));
    data.images.push_back(MakeTransientImage(depthDesc));
    data.images.push_back(MakeTransientImage(outDesc));

    // Pass 0: writes depth = 0.5
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraph, 0};
        pass.load  = LoadOp::CLEAR;
        pass.store = StoreOp::STORE;
        RasterDepthAttachment depth;
        depth.image = GraphImageHandle{kGraph, 1};
        depth.load  = LoadOp::CLEAR;
        depth.store = StoreOp::STORE;
        depth.clear = 1.f;
        pass.depth  = depth;
        RasterDraw draw{s0, {}, {3, 1, 0, 0}, {}};
        draw.depth.test    = true;
        draw.depth.write   = true;
        draw.depth.compare = CompareOp::LESS;
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Pass 1: reads depth via SubpassInput<float4> and writes sceneOut
    {
        FrameRasterPass pass;
        pass.color            = GraphImageHandle{kGraph, 2};
        pass.load             = LoadOp::CLEAR;
        pass.store            = StoreOp::STORE;
        pass.inputAttachments = {RasterInputAttachment{0, GraphImageHandle{kGraph, 1}, {}}};
        RasterDraw draw{s1, {}, {3, 1, 0, 0}, {}};
        RasterBindingDraft draft;
        draft.inputAttachments = {{0, 0, GraphImageHandle{kGraph, 1}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}}};
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Pass 2: Readback sceneOut
    {
        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraph, 0};
        copy.image                  = GraphImageHandle{kGraph, 2};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
    }
    data.exports.push_back({GraphBufferHandle{kGraph, 0}, 0, rbDesc.size});

    auto graph = std::make_shared<const FrozenFrameGraph>(kGraph, std::move(data));
    auto done  = ExecuteGraphAndCollect(*ctx, graph);
    ASSERT_EQ(done.status, FrameCompletionStatus::COMPLETE);
    EXPECT_EQ(done.telemetry.mergedRenderPasses, 1u);
    EXPECT_EQ(done.telemetry.mergedSubpasses, 2u);
    EXPECT_GE(done.telemetry.elidedStoreOps, 2u);

    const auto *px = pixelReadback->Map();
    ASSERT_NE(px, nullptr);
    EXPECT_NEAR(px[1], 64, 2);
    EXPECT_NEAR(px[2], 191, 2);
    EXPECT_EQ(px[3], 255);
#if defined(SKY_PLATFORM_MACOS)
    // MoltenVK translates depth SubpassInput to texture2d<float>.read() inside an argument buffer;
    // Intel macOS Metal returns 0 unless MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=0.
    const char *mvkArgBuf    = std::getenv("MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS");
    const bool  intelArgBufs = device->GetDeviceInfo().find("Intel") != std::string::npos &&
                               (!mvkArgBuf || std::strcmp(mvkArgBuf, "0") != 0);
    if (!intelArgBufs)
        EXPECT_NEAR(px[0], 128, 2);
#else
    EXPECT_NEAR(px[0], 128, 2);
#endif
    pixelReadback->UnMap();
}

TEST_P(VulkanTbdrSubpassTest, TailMsaaResolveMergeAndElidedMsaaStore)
{
    if (GetParam())
        GTEST_SKIP() << "Tail MSAA resolve merging applies to RenderPass2 subpasses";

    constexpr uint32_t kSize  = 8;
    constexpr uint64_t kGraph = 104;
    const char *kFs0 = R"(
[shader("fragment")]
float4 mainFS() : SV_Target0 { return float4(0.2, 0.0, 0.0, 1.0); }
)";
    const char *kFs1 = R"(
[shader("fragment")]
float4 mainFS() : SV_Target0 { return float4(0.0, 0.6, 0.0, 1.0); }
)";
    auto s0 = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kFs0);
    auto s1 = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kFs1);
    ASSERT_TRUE(s0 && s1);

    Buffer::Descriptor rbDesc{};
    rbDesc.size   = kSize * kSize * 4;
    rbDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    rbDesc.memory = MemoryType::GPU_TO_CPU;
    CounterPtr<Buffer> pixelReadback(device->CreateBuffer(rbDesc));

    Image::Descriptor msaaDesc{};
    msaaDesc.imageType   = ImageType::IMAGE_2D;
    msaaDesc.format      = PixelFormat::RGBA8_UNORM;
    msaaDesc.extent      = {kSize, kSize, 1};
    msaaDesc.mipLevels   = 1;
    msaaDesc.arrayLayers = 1;
    msaaDesc.samples     = SampleCount::X4;
    msaaDesc.usage       = ImageUsageFlagBit::RENDER_TARGET;
    msaaDesc.memory      = MemoryType::GPU_ONLY;

    Image::Descriptor resDesc = msaaDesc;
    resDesc.samples           = SampleCount::X1;
    resDesc.usage             = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;

    FrameGraphData data;
    data.buffers.push_back(MakeImportedBuffer(pixelReadback, rbDesc.size, CopyBufferState::HOST_READ));
    data.images.push_back(MakeTransientImage(msaaDesc));
    data.images.push_back(MakeTransientImage(resDesc));

    // Pass 0: MSAA base
    {
        FrameRasterPass pass;
        pass.color = GraphImageHandle{kGraph, 0};
        pass.load  = LoadOp::CLEAR;
        pass.store = StoreOp::STORE;
        pass.draws.push_back({s0, {}, {3, 1, 0, 0}, {}});
        data.passes.push_back(std::move(pass));
    }
    // Pass 1: MSAA additive + tail hardware resolve -> 1x target
    {
        FrameRasterPass       pass;
        RasterColorAttachment att{GraphImageHandle{kGraph, 0}, LoadOp::LOAD, StoreOp::STORE, ClearValue{}};
        att.resolve = RasterColorResolve{GraphImageHandle{kGraph, 1}, {}};
        pass.colors = {att};
        RasterDraw draw{s1, {}, {3, 1, 0, 0}, {}};
        draw.blend.blendEn  = true;
        draw.blend.srcColor = BlendFactor::ONE;
        draw.blend.dstColor = BlendFactor::ONE;
        draw.blend.srcAlpha = BlendFactor::ONE;
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Pass 2: Readback resolved 1x image
    {
        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraph, 0};
        copy.image                  = GraphImageHandle{kGraph, 1};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
    }
    data.exports.push_back({GraphBufferHandle{kGraph, 0}, 0, rbDesc.size});

    auto graph = std::make_shared<const FrozenFrameGraph>(kGraph, std::move(data));
    auto done  = ExecuteGraphAndCollect(*ctx, graph);
    ASSERT_EQ(done.status, FrameCompletionStatus::COMPLETE);
    EXPECT_EQ(done.telemetry.mergedRenderPasses, 1u);
    EXPECT_EQ(done.telemetry.mergedSubpasses, 2u);
    EXPECT_GE(done.telemetry.elidedStoreOps, 1u);

    const auto *px = pixelReadback->Map();
    ASSERT_NE(px, nullptr);
    EXPECT_NEAR(px[0], 51, 2);  // 0.2
    EXPECT_NEAR(px[1], 153, 2); // 0.6
    EXPECT_NEAR(px[2], 0, 2);
    EXPECT_EQ(px[3], 255);
    pixelReadback->UnMap();
}

TEST_P(VulkanTbdrSubpassTest, UnifiedSparseColorSlotChainWithFetchAndFetchAppend)
{
    if (!device->GetCapability().supportsTileLocalRead)
        GTEST_SKIP() << "Backend does not support tile-local read";

    constexpr uint32_t kSize  = 16;
    constexpr uint64_t kGraph = 5106;

    const char *kGbufFs = R"(
struct Out {
    float4 albedo : SV_Target0;
    float4 normal : SV_Target1;
};
[shader("fragment")]
Out mainFS() {
    Out o;
    o.albedo = float4(0.2, 0.0, 0.0, 1.0);
    o.normal = float4(0.0, 0.4, 0.0, 1.0);
    return o;
}
)";
    const char *kLightFs = R"(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };

[AuroraResource(0, 0, "tbdr/sparse_light")]
[[vk::binding(0, 0)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gAlbedo;
[AuroraResource(0, 1, "tbdr/sparse_light")]
[[vk::binding(1, 0)]] [[vk::input_attachment_index(1)]] SubpassInput<float4> gNormal;
struct LightOut {
    [[vk::location(2)]] float4 hdr : SV_Target2;
};
[shader("fragment")]
LightOut mainFS() {
    LightOut o;
    o.hdr = float4(gAlbedo.SubpassLoad().rgb + gNormal.SubpassLoad().rgb + float3(0.0, 0.0, 0.2), 1.0);
    return o;
}
)";
    const char *kFogFs = R"(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };

[AuroraResource(0, 0, "tbdr/sparse_fog")]
[[vk::binding(0, 0)]] [[vk::input_attachment_index(2)]] SubpassInput<float4> gHdr;
struct FogOut {
    [[vk::location(2)]] float4 hdr : SV_Target2;
};
[shader("fragment")]
FogOut mainFS() {
    FogOut o;
    o.hdr = float4(gHdr.SubpassLoad().rgb + float3(0.4, 0.2, 0.4), 1.0);
    return o;
}
)";

    const auto gbufShader  = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kGbufFs);
    const auto lightShader = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kLightFs);
    const auto fogShader   = CompileVulkanSlangGraphics(device, kSlangFullscreenVs, kFogFs);
    ASSERT_TRUE(gbufShader && lightShader && fogShader);

    auto ctx = std::unique_ptr<DeviceFrameContext>(device->CreateFrameContext({1, 2, 1}));
    ASSERT_TRUE(ctx);

    Image::Descriptor transientDesc{};
    transientDesc.imageType   = ImageType::IMAGE_2D;
    transientDesc.format      = PixelFormat::RGBA8_UNORM;
    transientDesc.extent      = {kSize, kSize, 1};
    transientDesc.mipLevels   = 1;
    transientDesc.arrayLayers = 1;
    transientDesc.samples     = SampleCount::X1;
    transientDesc.usage       = ImageUsageFlagBit::RENDER_TARGET;
    transientDesc.memory      = MemoryType::GPU_ONLY;

    Image::Descriptor outDesc = transientDesc;
    outDesc.usage             = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::INPUT_ATTACHMENT | ImageUsageFlagBit::TRANSFER_SRC;
    const ImagePtr hdrImg(device->CreateImage(outDesc));
    ASSERT_TRUE(hdrImg);

    Buffer::Descriptor rbDesc{};
    rbDesc.size   = kSize * kSize * 4;
    rbDesc.memory = MemoryType::GPU_TO_CPU;
    rbDesc.usage  = BufferUsageFlagBit::TRANSFER_DST;
    const BufferPtr pixelReadback(device->CreateBuffer(rbDesc));
    ASSERT_TRUE(pixelReadback);

    FrameGraphData data;
    data.images.push_back(MakeTransientImage(transientDesc));                                                                          // 0: Albedo
    data.images.push_back(MakeTransientImage(transientDesc));                                                                          // 1: Normal
    data.images.push_back({FrameImageReference(hdrImg), outDesc, ImageLayout::UNDEFINED, ImageLayout::TRANSFER_SRC, false, false});    // 2: HDR
    data.buffers.push_back(MakeImportedBuffer(pixelReadback, rbDesc.size, CopyBufferState::HOST_READ));

    // Subpass 0: Append albedo@0, normal@1
    {
        FrameRasterPass pass;
        pass.colors = {
            {GraphImageHandle{kGraph, 0}, LoadOp::CLEAR, StoreOp::STORE, {}, {}, std::nullopt, 0},
            {GraphImageHandle{kGraph, 1}, LoadOp::CLEAR, StoreOp::STORE, {}, {}, std::nullopt, 1},
        };
        pass.draws.push_back({gbufShader, {}, {3, 1, 0, 0}, {}});
        data.passes.push_back(std::move(pass));
    }
    // Subpass 1: Fetch albedo@0 + normal@1, Append hdr@2 (sparse SV_Target2!)
    {
        FrameRasterPass pass;
        pass.colors           = {{GraphImageHandle{kGraph, 2}, LoadOp::CLEAR, StoreOp::STORE, {}, {}, std::nullopt, 2}};
        pass.inputAttachments = {
            {0, GraphImageHandle{kGraph, 0}, {}},
            {1, GraphImageHandle{kGraph, 1}, {}},
        };
        RasterDraw         draw{lightShader, {}, {3, 1, 0, 0}, {}};
        RasterBindingDraft draft;
        draft.inputAttachments = {
            {0, 0, GraphImageHandle{kGraph, 0}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}},
            {0, 1, GraphImageHandle{kGraph, 1}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}},
        };
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Subpass 2: Fetch hdr@2 + Append hdr@2 (Read-Write at sparse SV_Target2!)
    {
        FrameRasterPass pass;
        pass.colors           = {{GraphImageHandle{kGraph, 2}, LoadOp::LOAD, StoreOp::STORE, {}, {}, std::nullopt, 2}};
        pass.inputAttachments = {{2, GraphImageHandle{kGraph, 2}, {}}};
        EXPECT_TRUE(HasColorLocalRead(pass));
        RasterDraw         draw{fogShader, {}, {3, 1, 0, 0}, {}};
        RasterBindingDraft draft;
        draft.inputAttachments = {{0, 0, GraphImageHandle{kGraph, 2}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}}};
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
        pass.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(pass));
    }
    // Pass 3: Readback
    {
        BufferImageCopyPass copy;
        copy.buffer                 = GraphBufferHandle{kGraph, 0};
        copy.image                  = GraphImageHandle{kGraph, 2};
        copy.direction              = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.imageExtent     = {kSize, kSize, 1};
        copy.region.subRange.layers = 1;
        data.passes.push_back(copy);
    }
    data.exports.push_back({GraphBufferHandle{kGraph, 0}, 0, rbDesc.size});

    auto graph = std::make_shared<const FrozenFrameGraph>(kGraph, std::move(data));
    auto done  = ExecuteGraphAndCollect(*ctx, graph);
    ASSERT_EQ(done.status, FrameCompletionStatus::COMPLETE);
    EXPECT_EQ(done.telemetry.mergedRenderPasses, 1u);
    EXPECT_EQ(done.telemetry.mergedSubpasses, 3u);
    EXPECT_GE(done.telemetry.elidedStoreOps, 2u);

    const auto *px = pixelReadback->Map();
    ASSERT_NE(px, nullptr);
    EXPECT_NEAR(px[0], 153, 2); // 0.2 + 0.4 = 0.6
    EXPECT_NEAR(px[1], 153, 2); // 0.4 + 0.2 = 0.6
    EXPECT_NEAR(px[2], 153, 2); // 0.2 + 0.4 = 0.6
    EXPECT_EQ(px[3], 255);
    pixelReadback->UnMap();
}

INSTANTIATE_TEST_SUITE_P(VulkanPaths,
                         VulkanTbdrSubpassTest,
                         ::testing::Values(false, true),
                         [](const ::testing::TestParamInfo<bool> &info) {
                             return info.param ? "DynamicRenderingLocalRead" : "RenderPass2";
                         });
