#include <aurora/rdg/FrameBindings.h>
#include <aurora/rhi/Device.h>
#include <common/FrameTransientPool.h>
#include <common/RenderPassPlanner.h>
#include <gtest/gtest.h>

using namespace sky::aurora;

namespace {
    constexpr uint64_t kGraphId = 42;

    struct DummyBuffer final : Buffer {
        Device    *dev = nullptr;
        Descriptor desc;
        explicit DummyBuffer(Device *d, const Descriptor &in) : dev(d), desc(in) {}
        const Device     *GetDevice() const noexcept override { return dev; }
        uint64_t          GetSize() const override { return desc.size; }
        const Descriptor &GetDescriptor() const override { return desc; }
    };

    struct DummyImage final : Image {
        Device    *dev = nullptr;
        Descriptor desc;
        explicit DummyImage(Device *d, const Descriptor &in) : dev(d), desc(in) {}
        const Device     *GetDevice() const noexcept override { return dev; }
        const Descriptor &GetDescriptor() const noexcept override { return desc; }
        uint64_t          GetMipLayerCount() const noexcept override { return uint64_t(desc.mipLevels) * desc.arrayLayers; }
    };

    struct DummyTbdrDevice final : Device {
        uint32_t memorylessAllocations = 0;
        uint32_t dramAllocations       = 0;

        DummyTbdrDevice()
        {
            capability.supportsTransientHeapAliasing = false;
            capability.supportsMemoryless            = true;
            capability.maxTileColorBytesPerPixel     = 64;
        }
        API             GetAPI() const override { return API::METAL; }
        void            WaitIdle() const override {}
        Fence          *CreateFence(const Fence::Descriptor &) override { return nullptr; }
        Semaphore      *CreateSema(const Semaphore::Descriptor &) override { return nullptr; }
        Buffer         *CreateBuffer(const Buffer::Descriptor &d) override { return new DummyBuffer(this, d); }
        Image          *CreateImage(const Image::Descriptor &d) override
        {
            if (d.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
                ++memorylessAllocations;
            else
                ++dramAllocations;
            return new DummyImage(this, d);
        }
        Sampler        *CreateSampler(const Sampler::Descriptor &) override { return nullptr; }
        ResourceGroup  *CreateResourceGroup(const ResourceGroup::Descriptor &) override { return nullptr; }
        DescriptorHeap *CreateDescriptorHeap(const DescriptorHeap::Descriptor &) override { return nullptr; }
        SwapChain      *CreateSwapChain(const SwapChain::Descriptor &) override { return nullptr; }
        ShaderFunction *CreateShaderFunction(const ShaderFunction::Descriptor &) override { return nullptr; }
        Shader         *CreateShader(const Shader::Descriptor &) override { return nullptr; }
        GraphicsPipeline *CreatePipelineState(const GraphicsPipeline::Descriptor &) override { return nullptr; }
        ComputePipeline  *CreatePipelineState(const ComputePipeline::Descriptor &) override { return nullptr; }
        PixelFormatFeatureFlags GetFormatFeatureFlags(PixelFormat) const override { return {}; }
        DeviceFrameContext     *CreateFrameContext(const DeviceFrameContextInitInfo &) override { return nullptr; }
        DirectFrameContext     *CreateDirectFrameContext(const DeviceFrameContextInitInfo &) override { return nullptr; }
        Queue                  *GetQueue(QueueType) override { return nullptr; }
        CommandPool            *CreateCommandPool(QueueType) override { return nullptr; }
        bool                    OnInit(const DeviceInit &) override { return true; }
        void                    UpdateDeviceCaps() override {}
    };

    struct DummyInputShader final : Shader {
        ShaderReflection refl;
        explicit DummyInputShader(ShaderReflection r) : refl(std::move(r)) {}
        const ShaderReflection &GetReflection() const override { return refl; }
    };

    FrameGraphImage MakeTransientColor(PixelFormat fmt, uint32_t w, uint32_t h, SampleCount samples = SampleCount::X1)
    {
        FrameGraphImage img;
        img.transient              = true;
        img.initial                = ImageLayout::UNDEFINED;
        img.final                  = ImageLayout::GENERAL;
        img.descriptor.format      = fmt;
        img.descriptor.extent      = {w, h, 1};
        img.descriptor.samples     = samples;
        img.descriptor.usage       = ImageUsageFlagBit::RENDER_TARGET;
        img.descriptor.memory      = MemoryType::GPU_ONLY;
        return img;
    }

    FrameGraphImage MakeTransientDepth(uint32_t w, uint32_t h, SampleCount samples = SampleCount::X1)
    {
        FrameGraphImage img;
        img.transient          = true;
        img.initial            = ImageLayout::UNDEFINED;
        img.final              = ImageLayout::GENERAL;
        img.descriptor.format  = PixelFormat::D32;
        img.descriptor.extent  = {w, h, 1};
        img.descriptor.samples = samples;
        img.descriptor.usage   = ImageUsageFlagBit::DEPTH_STENCIL;
        img.descriptor.memory  = MemoryType::GPU_ONLY;
        return img;
    }

    FrameGraphImage MakeImportedColor(DummyTbdrDevice &dev, PixelFormat fmt, uint32_t w, uint32_t h, ImageUsageFlags extra = {})
    {
        Image::Descriptor desc;
        desc.format = fmt;
        desc.extent = {w, h, 1};
        desc.usage  = ImageUsageFlagBit::RENDER_TARGET | extra;
        desc.memory = MemoryType::GPU_ONLY;
        FrameGraphImage img;
        img.image       = ImagePtr(dev.CreateImage(desc));
        img.descriptor  = desc;
        img.initial     = ImageLayout::UNDEFINED;
        img.final       = ImageLayout::TRANSFER_SRC;
        img.transient   = false;
        return img;
    }

    ShaderPtr MakeDeferredInputShader(std::initializer_list<uint32_t> slots)
    {
        ShaderReflection refl;
        refl.complete     = true;
        refl.kind         = ShaderReflectionKind::PROGRAM;
        refl.bindingModel = ShaderBindingModel::VULKAN_DESCRIPTORS;
        refl.stages       = ShaderStageFlagBit::VS | ShaderStageFlagBit::FS;
        uint32_t binding  = 0;
        for (const uint32_t slot : slots) {
            ShaderResource res;
            res.name                 = "gInput" + std::to_string(slot);
            res.type                 = ShaderResourceType::INPUT_ATTACHMENT;
            res.set                  = 1;
            res.binding              = binding;
            res.access               = ShaderResourceAccess::READ_ONLY;
            res.stages               = ShaderStageFlagBit::FS;
            res.texture              = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 4, false, false};
            res.declarationOwner     = "test/deferred";
            res.inputAttachmentIndex = slot;
            refl.resources.push_back(res);
            refl.declarations.push_back(res);
            refl.nativeBindings.push_back({1, binding, ShaderStageFlagBit::FS, binding, ShaderNativeCategory::DESCRIPTOR, 1, 1});
            ++binding;
        }
        return ShaderPtr(new DummyInputShader(std::move(refl)));
    }
} // namespace

TEST(RenderPassPlannerTest, ClustersIndependentPassOutOfDeferredChainAndDerivesMemoryless)
{
    DummyTbdrDevice device;
    FrameGraphData  data;
    // Buffers 0 & 1 for an intervening independent BufferCopyPass.
    Buffer::Descriptor srcDesc{256, BufferUsageFlagBit::TRANSFER_SRC, MemoryType::GPU_ONLY};
    Buffer::Descriptor dstDesc{256, BufferUsageFlagBit::TRANSFER_DST, MemoryType::GPU_ONLY};
    data.buffers.push_back({BufferPtr(device.CreateBuffer(srcDesc)), 256, CopyBufferState::COPY_SOURCE, CopyBufferState::COPY_SOURCE, true});
    data.buffers.push_back({BufferPtr(device.CreateBuffer(dstDesc)), 256, CopyBufferState::COMMON, CopyBufferState::COPY_DESTINATION, false});

    // Images: 0=Albedo (transient), 1=Normal (transient), 2=Depth (transient), 3=SceneColor (imported export).
    data.images.push_back(MakeTransientColor(PixelFormat::RGBA8_UNORM, 128, 128));
    data.images.push_back(MakeTransientColor(PixelFormat::RGBA16_SFLOAT, 128, 128));
    data.images.push_back(MakeTransientDepth(128, 128));
    data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA16_SFLOAT, 128, 128));
    device.dramAllocations = 0;

    // Pass 0: GBuffer writes Albedo, Normal, Depth (all with default StoreOp::STORE).
    {
        FrameRasterPass gbuffer;
        gbuffer.colors = {
            {GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE},
            {GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE},
        };
        gbuffer.depth = RasterDepthAttachment{GraphImageHandle{kGraphId, 2}, LoadOp::CLEAR, StoreOp::STORE, 1.0f};
        data.passes.push_back(std::move(gbuffer));
    }
    // Pass 1: Independent buffer copy sitting between GBuffer and DeferredLighting.
    {
        BufferCopyPass copy;
        copy.source      = GraphBufferHandle{kGraphId, 0};
        copy.destination = GraphBufferHandle{kGraphId, 1};
        copy.size        = 256;
        data.passes.push_back(copy);
    }
    // Pass 2: DeferredLighting reads Albedo (slot 0) + Normal (slot 1) via inputAttachments and writes SceneColor.
    {
        FrameRasterPass lighting;
        lighting.colors           = {{GraphImageHandle{kGraphId, 3}, LoadOp::CLEAR, StoreOp::STORE}};
        lighting.inputAttachments = {
            {0, GraphImageHandle{kGraphId, 0}, {}},
            {1, GraphImageHandle{kGraphId, 1}, {}},
        };
        RasterDraw draw;
        draw.shader              = MakeDeferredInputShader({0, 1});
        draw.command.vertexCount = 3;
        RasterBindingDraft draft;
        draft.inputAttachments = {
            {1, 0, GraphImageHandle{kGraphId, 0}, {}},
            {1, 1, GraphImageHandle{kGraphId, 1}, {}},
        };
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
        lighting.draws.push_back(std::move(draw));
        data.passes.push_back(std::move(lighting));
    }

    data.exports.push_back({GraphBufferHandle{kGraphId, 1}, 0, 256});
    data.imageExports.push_back(GraphImageHandle{kGraphId, 3});

    FrozenFrameGraph graph(kGraphId, std::move(data));
    auto             analyzed = AnalyzeFrameGraph(graph);
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    const auto &analysis = std::get<FrameGraphAnalysis>(analyzed);
    ASSERT_EQ(analysis.livePasses, (std::vector<uint32_t>{0, 1, 2}));

    RenderPassMergePolicy policy;
    policy.allowPassClustering             = true;
    policy.allowSubpassMerge               = true;
    policy.allowInputAttachments           = true;
    policy.allowDepthInputAttachment       = true;
    policy.allowIndependentOutputRemapping = true;
    policy.supportsMemoryless              = true;

    auto planned = PlanRenderPasses(graph.GetData(), analysis, policy);
    ASSERT_TRUE(std::holds_alternative<RenderPassPlan>(planned));
    const auto &plan = std::get<RenderPassPlan>(planned);

    // Independent copy was moved after the merged [GBuffer, DeferredLighting] RenderPass.
    EXPECT_EQ(plan.scheduledPasses, (std::vector<uint32_t>{0, 2, 1}));
    ASSERT_EQ(plan.renderPasses.size(), 1u);
    EXPECT_EQ(plan.mergedRenderPasses, 1u);
    EXPECT_EQ(plan.mergedSubpasses, 2u);
    EXPECT_EQ(plan.elidedStoreOps, 3u); // Albedo, Normal, Depth stores elided to DONT_CARE
    EXPECT_EQ(plan.memorylessImageCount, 3u);
    EXPECT_GT(plan.memorylessSavedBytes, 0u);
    EXPECT_EQ(plan.memorylessImages[0], 1u);
    EXPECT_EQ(plan.memorylessImages[1], 1u);
    EXPECT_EQ(plan.memorylessImages[2], 1u);
    EXPECT_EQ(plan.memorylessImages[3], 0u);
    EXPECT_EQ(plan.transientInputAttachmentImages[0], 1u);
    EXPECT_EQ(plan.transientInputAttachmentImages[1], 1u);

    const auto &rp = plan.renderPasses[0];
    ASSERT_EQ(rp.subpasses.size(), 2u);
    EXPECT_EQ(rp.colorAttachmentCount, 3u); // Albedo(0), Normal(1), SceneColor(2)
    EXPECT_EQ(rp.subpasses[0].colorAttachments, (std::vector<uint32_t>{0, 1}));
    EXPECT_EQ(rp.subpasses[1].colorAttachments, (std::vector<uint32_t>{2}));
    EXPECT_EQ(rp.subpasses[1].inputAttachments, (std::vector<uint32_t>{0, 1}));
    EXPECT_EQ(rp.attachments[0].store, StoreOp::DONT_CARE);
    EXPECT_EQ(rp.attachments[1].store, StoreOp::DONT_CARE);
    EXPECT_EQ(rp.attachments[2].store, StoreOp::STORE);
    EXPECT_TRUE(rp.attachments[0].memoryless);
    EXPECT_TRUE(rp.attachments[1].memoryless);
    EXPECT_FALSE(rp.attachments[2].memoryless);

    // FrameTransientPool honors memoryless hints with 0 physical DRAM bytes.
    FrameTransientPool         pool(device, {.objects = 16, .bytes = 1024 * 1024, .aliasingMode = TransientAliasingMode::OBJECT});
    FrameTransientAcquireHints hints{plan.scheduledBufferLifetimes, plan.scheduledImageLifetimes, plan.memorylessImages,
                                     plan.transientInputAttachmentImages};
    auto acquired = pool.Acquire(graph.GetData(), analysis, 1, &hints);
    ASSERT_TRUE(std::holds_alternative<FrameResourceBindings>(acquired));
    const auto &bindings = std::get<FrameResourceBindings>(acquired);
    EXPECT_EQ(bindings.transientPhysicalBytes, 0u);
    EXPECT_GT(bindings.transientLogicalBytes, 0u);
    EXPECT_EQ(device.memorylessAllocations, 3u);
    EXPECT_EQ(device.dramAllocations, 0u);
    EXPECT_TRUE(bindings.effectiveImageDescriptors[0].usage.TestBit(ImageUsageFlagBit::TRANSIENT));
    EXPECT_TRUE(bindings.effectiveImageDescriptors[0].usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT));
}

TEST(RenderPassPlannerTest, ThreeSubpassChainComputesPreserveAttachmentsAndTailResolve)
{
    DummyTbdrDevice device;
    FrameGraphData  data;
    // 0: MSAA Color0, 1: MSAA Color1, 2: Single-sample Resolve target (imported export).
    data.images.push_back(MakeTransientColor(PixelFormat::RGBA8_UNORM, 64, 64, SampleCount::X4));
    data.images.push_back(MakeTransientColor(PixelFormat::RGBA8_UNORM, 64, 64, SampleCount::X4));
    data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA8_UNORM, 64, 64));

    // Subpass 0 writes Color0 + Color1.
    {
        FrameRasterPass p;
        p.colors = {
            {GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE},
            {GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE},
        };
        data.passes.push_back(std::move(p));
    }
    // Subpass 1 touches Color0 only; Color1 must appear in preserveAttachments.
    {
        FrameRasterPass p;
        p.colors = {{GraphImageHandle{kGraphId, 0}, LoadOp::LOAD, StoreOp::STORE}};
        data.passes.push_back(std::move(p));
    }
    // Subpass 2 reads Color1 via inputAttachments[0], writes Color0 with tail MSAA resolve -> Resolve0.
    {
        FrameRasterPass p;
        RasterColorAttachment c0{GraphImageHandle{kGraphId, 0}, LoadOp::LOAD, StoreOp::STORE};
        c0.resolve = RasterColorResolve{GraphImageHandle{kGraphId, 2}, {}};
        p.colors           = {c0};
        p.inputAttachments = {{0, GraphImageHandle{kGraphId, 1}, {}}};
        data.passes.push_back(std::move(p));
    }
    data.imageExports.push_back(GraphImageHandle{kGraphId, 2});

    FrozenFrameGraph graph(kGraphId, std::move(data));
    auto             analyzed = AnalyzeFrameGraph(graph);
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    const auto &analysis = std::get<FrameGraphAnalysis>(analyzed);

    RenderPassMergePolicy policy;
    policy.allowInputAttachments = true;
    policy.allowTailResolveMerge = true;
    policy.supportsMemoryless    = true;
    auto planned = PlanRenderPasses(graph.GetData(), analysis, policy);
    ASSERT_TRUE(std::holds_alternative<RenderPassPlan>(planned));
    const auto &plan = std::get<RenderPassPlan>(planned);

    ASSERT_EQ(plan.renderPasses.size(), 1u);
    const auto &rp = plan.renderPasses[0];
    ASSERT_EQ(rp.subpasses.size(), 3u);
    EXPECT_EQ(rp.subpasses[1].preserveAttachments, (std::vector<uint32_t>{1u}));
    ASSERT_EQ(rp.subpasses[2].colorResolveAttachments.size(), 1u);
    EXPECT_NE(rp.subpasses[2].colorResolveAttachments[0], UINT32_MAX);
    EXPECT_EQ(plan.memorylessImageCount, 2u);
    EXPECT_EQ(plan.memorylessImages[0], 1u);
    EXPECT_EQ(plan.memorylessImages[1], 1u);
    EXPECT_EQ(plan.memorylessImages[2], 0u);
}

TEST(RenderPassPlannerTest, TileBudgetAutoSplitsAndMetalEnforcesSlotAlignment)
{
    DummyTbdrDevice device;
    // Part 1: Tile memory budget (32 B/px) splits two passes whose union requires 40 B/px (5 x RGBA16F).
    {
        FrameGraphData data;
        for (int i = 0; i < 5; ++i)
            data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA16_SFLOAT, 64, 64));
        {
            FrameRasterPass p0;
            p0.colors = {
                {GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE},
                {GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE},
            };
            data.passes.push_back(std::move(p0));
        }
        {
            FrameRasterPass p1;
            p1.colors = {
                {GraphImageHandle{kGraphId, 2}, LoadOp::CLEAR, StoreOp::STORE},
                {GraphImageHandle{kGraphId, 3}, LoadOp::CLEAR, StoreOp::STORE},
                {GraphImageHandle{kGraphId, 4}, LoadOp::CLEAR, StoreOp::STORE},
            };
            data.passes.push_back(std::move(p1));
        }
        for (uint32_t i = 0; i < 5; ++i)
            data.imageExports.push_back(GraphImageHandle{kGraphId, i});

        FrozenFrameGraph graph(kGraphId, std::move(data));
        const auto       analysis = std::get<FrameGraphAnalysis>(AnalyzeFrameGraph(graph));
        RenderPassMergePolicy apple3;
        apple3.maxTileColorBytesPerPixel = 32;
        const auto planned = std::get<RenderPassPlan>(PlanRenderPasses(graph.GetData(), analysis, apple3));
        EXPECT_EQ(planned.renderPasses.size(), 2u);
        EXPECT_EQ(planned.mergedRenderPasses, 0u);
    }

    // Part 2: Apple GPU slot-aligned deferred merge (SceneColor=slot 0, Albedo=slot 1, Normal=slot 2).
    {
        FrameGraphData data;
        data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA16_SFLOAT, 64, 64)); // 0: SceneColor
        data.images.push_back(MakeTransientColor(PixelFormat::RGBA8_UNORM, 64, 64));          // 1: Albedo
        data.images.push_back(MakeTransientColor(PixelFormat::RGBA16_SFLOAT, 64, 64));        // 2: Normal
        {
            FrameRasterPass p0;
            p0.colors = {
                {GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE},
                {GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE},
                {GraphImageHandle{kGraphId, 2}, LoadOp::CLEAR, StoreOp::STORE},
            };
            data.passes.push_back(std::move(p0));
        }
        {
            FrameRasterPass p1;
            p1.colors           = {{GraphImageHandle{kGraphId, 0}, LoadOp::LOAD, StoreOp::STORE}};
            p1.inputAttachments = {
                {1, GraphImageHandle{kGraphId, 1}, {}},
                {2, GraphImageHandle{kGraphId, 2}, {}},
            };
            data.passes.push_back(std::move(p1));
        }
        data.imageExports.push_back(GraphImageHandle{kGraphId, 0});

        FrozenFrameGraph graph(kGraphId, std::move(data));
        const auto       analysis = std::get<FrameGraphAnalysis>(AnalyzeFrameGraph(graph));

        RenderPassMergePolicy metalApple;
        metalApple.allowInputAttachments           = true;
        metalApple.allowDepthInputAttachment       = false;
        metalApple.allowIndependentOutputRemapping = false;
        metalApple.supportsMemoryless              = true;
        metalApple.maxTileColorBytesPerPixel       = 64;
        auto ok = PlanRenderPasses(graph.GetData(), analysis, metalApple);
        ASSERT_TRUE(std::holds_alternative<RenderPassPlan>(ok));
        const auto &plan = std::get<RenderPassPlan>(ok);
        ASSERT_EQ(plan.renderPasses.size(), 1u);
        EXPECT_EQ(plan.mergedSubpasses, 2u);
        EXPECT_EQ(plan.memorylessImageCount, 2u);
        EXPECT_EQ(plan.memorylessImages[1], 1u);
        EXPECT_EQ(plan.memorylessImages[2], 1u);

        // Non-Apple Metal IMR policy rejects inputAttachments with explicit UNSUPPORTED.
        RenderPassMergePolicy metalImr;
        metalImr.allowInputAttachments = false;
        auto rejected = PlanRenderPasses(graph.GetData(), analysis, metalImr);
        ASSERT_TRUE(std::holds_alternative<FrameError>(rejected));
        EXPECT_EQ(std::get<FrameError>(rejected).code, FrameErrorCode::UNSUPPORTED);
    }

    // Part 3: Depth input attachment is accepted on Vulkan policy and rejected on Metal policy.
    {
        FrameGraphData data;
        data.images.push_back(MakeTransientDepth(64, 64));
        data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA8_UNORM, 64, 64));
        {
            FrameRasterPass p0;
            p0.depth = RasterDepthAttachment{GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE, 1.0f};
            data.passes.push_back(std::move(p0));
        }
        {
            FrameRasterPass p1;
            p1.colors           = {{GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE}};
            p1.inputAttachments = {{0, GraphImageHandle{kGraphId, 0}, {}}};
            data.passes.push_back(std::move(p1));
        }
        data.imageExports.push_back(GraphImageHandle{kGraphId, 1});
        FrozenFrameGraph graph(kGraphId, std::move(data));
        const auto       analysis = std::get<FrameGraphAnalysis>(AnalyzeFrameGraph(graph));

        RenderPassMergePolicy metalApple;
        metalApple.allowInputAttachments           = true;
        metalApple.allowDepthInputAttachment       = false;
        metalApple.allowIndependentOutputRemapping = false;
        auto metalRejected = PlanRenderPasses(graph.GetData(), analysis, metalApple);
        ASSERT_TRUE(std::holds_alternative<FrameError>(metalRejected));
        EXPECT_EQ(std::get<FrameError>(metalRejected).code, FrameErrorCode::UNSUPPORTED);

        RenderPassMergePolicy vulkanRp2;
        vulkanRp2.allowInputAttachments     = true;
        vulkanRp2.allowDepthInputAttachment = true;
        auto vkOk = PlanRenderPasses(graph.GetData(), analysis, vulkanRp2);
        ASSERT_TRUE(std::holds_alternative<RenderPassPlan>(vkOk));
        EXPECT_EQ(std::get<RenderPassPlan>(vkOk).renderPasses.size(), 1u);
    }
}

TEST(RenderPassPlannerTest, AnalysisRejectsInvalidInputAttachmentsAndUnguardedSelfAliasing)
{
    DummyTbdrDevice device;
    // Fetch+Append self-aliasing with LoadOp::CLEAR must be rejected.
    {
        FrameGraphData data;
        data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA8_UNORM, 32, 32, ImageUsageFlagBit::INPUT_ATTACHMENT));
        data.images[0].initialized = true;
        data.images[0].initial     = ImageLayout::COLOR_ATTACHMENT;
        FrameRasterPass p;
        p.colors           = {{GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE}};
        p.inputAttachments = {{0, GraphImageHandle{kGraphId, 0}, {}}};
        data.passes.push_back(std::move(p));
        data.imageExports.push_back(GraphImageHandle{kGraphId, 0});
        FrozenFrameGraph g(kGraphId, std::move(data));
        auto             res = AnalyzeFrameGraph(g);
        ASSERT_TRUE(std::holds_alternative<FrameError>(res));
        EXPECT_EQ(std::get<FrameError>(res).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // Same Fetch+Append self-aliasing WITH LoadOp::LOAD succeeds analysis and sets HasColorLocalRead().
    {
        FrameGraphData data;
        data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA8_UNORM, 32, 32, ImageUsageFlagBit::INPUT_ATTACHMENT));
        data.images[0].initialized = true;
        data.images[0].initial     = ImageLayout::COLOR_ATTACHMENT;
        FrameRasterPass p;
        p.colors           = {{GraphImageHandle{kGraphId, 0}, LoadOp::LOAD, StoreOp::STORE}};
        p.inputAttachments = {{0, GraphImageHandle{kGraphId, 0}, {}}};
        EXPECT_TRUE(HasColorLocalRead(p));
        data.passes.push_back(std::move(p));
        data.imageExports.push_back(GraphImageHandle{kGraphId, 0});
        FrozenFrameGraph g(kGraphId, std::move(data));
        EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(g)));
    }
    // Sparse explicit color slot (p0 writes 0,1; p1 fetches 0,1 and writes slot 2) merges on Apple Metal & Vulkan.
    {
        FrameGraphData data;
        data.images.push_back(MakeTransientColor(PixelFormat::RGBA8_UNORM, 64, 64));           // 0: Albedo
        data.images.push_back(MakeTransientColor(PixelFormat::RGBA8_UNORM, 64, 64));           // 1: Normal
        data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA16_SFLOAT, 64, 64));  // 2: HDR
        {
            FrameRasterPass p0;
            p0.colors = {
                {GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE, {}, {}, std::nullopt, 0},
                {GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE, {}, {}, std::nullopt, 1},
            };
            data.passes.push_back(std::move(p0));
        }
        {
            FrameRasterPass p1;
            p1.colors           = {{GraphImageHandle{kGraphId, 2}, LoadOp::CLEAR, StoreOp::STORE, {}, {}, std::nullopt, 2}};
            p1.inputAttachments = {
                {0, GraphImageHandle{kGraphId, 0}, {}},
                {1, GraphImageHandle{kGraphId, 1}, {}},
            };
            data.passes.push_back(std::move(p1));
        }
        data.imageExports.push_back(GraphImageHandle{kGraphId, 2});
        FrozenFrameGraph g(kGraphId, std::move(data));
        const auto       analysis = std::get<FrameGraphAnalysis>(AnalyzeFrameGraph(g));

        RenderPassMergePolicy metalApple;
        metalApple.allowInputAttachments           = true;
        metalApple.allowDepthInputAttachment       = false;
        metalApple.allowIndependentOutputRemapping = false;
        metalApple.allowSparseColorSlots           = true;
        metalApple.supportsMemoryless              = true;
        metalApple.maxTileColorBytesPerPixel       = 64;
        auto metalPlan = PlanRenderPasses(g.GetData(), analysis, metalApple);
        ASSERT_TRUE(std::holds_alternative<RenderPassPlan>(metalPlan));
        const auto &mp = std::get<RenderPassPlan>(metalPlan);
        ASSERT_EQ(mp.renderPasses.size(), 1u);
        EXPECT_EQ(mp.mergedSubpasses, 2u);
        EXPECT_EQ(mp.memorylessImageCount, 2u);
        EXPECT_EQ(mp.renderPasses[0].subpasses[1].colorAttachments, (std::vector<uint32_t>{UINT32_MAX, UINT32_MAX, 2u}));
        EXPECT_EQ(mp.renderPasses[0].subpasses[1].colorAttachmentSources, (std::vector<uint32_t>{UINT32_MAX, UINT32_MAX, 0u}));
    }
    // Duplicate explicit color attachment slot is rejected.
    {
        FrameGraphData data;
        data.images.push_back(MakeTransientColor(PixelFormat::RGBA8_UNORM, 32, 32));
        data.images.push_back(MakeTransientColor(PixelFormat::RGBA8_UNORM, 32, 32));
        FrameRasterPass p;
        p.colors = {
            {GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE, {}, {}, std::nullopt, 1},
            {GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE, {}, {}, std::nullopt, 1},
        };
        data.passes.push_back(std::move(p));
        data.imageExports.push_back(GraphImageHandle{kGraphId, 0});
        FrozenFrameGraph g(kGraphId, std::move(data));
        auto             res = AnalyzeFrameGraph(g);
        ASSERT_TRUE(std::holds_alternative<FrameError>(res));
        EXPECT_EQ(std::get<FrameError>(res).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // Imported inputAttachment lacking INPUT_ATTACHMENT usage is rejected.
    {
        FrameGraphData data;
        data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA8_UNORM, 32, 32));
        data.images[0].initialized = true;
        data.images[0].initial     = ImageLayout::SHADER_READ_ONLY;
        data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA8_UNORM, 32, 32));
        FrameRasterPass p;
        p.colors           = {{GraphImageHandle{kGraphId, 1}, LoadOp::CLEAR, StoreOp::STORE}};
        p.inputAttachments = {{0, GraphImageHandle{kGraphId, 0}, {}}};
        data.passes.push_back(std::move(p));
        data.imageExports.push_back(GraphImageHandle{kGraphId, 1});
        FrozenFrameGraph g(kGraphId, std::move(data));
        auto             res = AnalyzeFrameGraph(g);
        ASSERT_TRUE(std::holds_alternative<FrameError>(res));
        EXPECT_EQ(std::get<FrameError>(res).code, FrameErrorCode::INVALID_ARGUMENT);
    }
}

TEST(RenderPassPlannerTest, RejectsMergeWhenEarlierSubpassSampledIncomingDepthAttachment)
{
    DummyTbdrDevice device;
    for (const bool readOnlyDepth : {true, false}) {
        FrameGraphData data;
        data.images.push_back(MakeImportedColor(device, PixelFormat::RGBA16_SFLOAT, 64, 64)); // 0: color
        auto depth = MakeTransientDepth(64, 64);
        depth.descriptor.usage |= ImageUsageFlagBit::SAMPLED;
        data.images.push_back(depth); // 1: sceneDepth

        // Pass 0 (opaque): writes color and sceneDepth.
        {
            FrameRasterPass p0;
            p0.colors = {{GraphImageHandle{kGraphId, 0}, LoadOp::CLEAR, StoreOp::STORE}};
            p0.depth  = RasterDepthAttachment{
                 .image    = GraphImageHandle{kGraphId, 1},
                 .load     = LoadOp::CLEAR,
                 .store    = StoreOp::STORE,
                 .clear    = 1.f,
                 .readOnly = false,
            };
            data.passes.push_back(std::move(p0));
        }
        // Pass 1 (weather/post): renders into color (no depth attachment) while sampling sceneDepth.
        {
            ShaderReflection refl;
            refl.complete     = true;
            refl.kind         = ShaderReflectionKind::PROGRAM;
            refl.bindingModel = ShaderBindingModel::VULKAN_DESCRIPTORS;
            refl.stages       = ShaderStageFlagBit::VS | ShaderStageFlagBit::FS;
            ShaderResource res;
            res.name             = "gDepth";
            res.type             = ShaderResourceType::SAMPLED_IMAGE;
            res.set              = 1;
            res.binding          = 0;
            res.access           = ShaderResourceAccess::READ_ONLY;
            res.stages           = ShaderStageFlagBit::FS;
            res.texture          = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 1, false, false};
            res.declarationOwner = "test/sampled_depth";
            refl.resources.push_back(res);
            refl.declarations.push_back(res);
            refl.nativeBindings.push_back({1, 0, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::DESCRIPTOR, 1, 1});

            RasterDraw draw;
            draw.shader              = ShaderPtr(new DummyInputShader(std::move(refl)));
            draw.command.vertexCount = 3;
            RasterBindingDraft draft;
            draft.images.push_back({1u, 0u, GraphImageHandle{kGraphId, 1}, {}});
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));

            FrameRasterPass p1;
            p1.colors = {{GraphImageHandle{kGraphId, 0}, LoadOp::LOAD, StoreOp::STORE}};
            p1.draws.push_back(std::move(draw));
            data.passes.push_back(std::move(p1));
        }
        // Pass 2 (transparent): renders into color and introduces sceneDepth as a depth attachment.
        {
            FrameRasterPass p2;
            p2.colors = {{GraphImageHandle{kGraphId, 0}, LoadOp::LOAD, StoreOp::STORE}};
            p2.depth  = RasterDepthAttachment{
                 .image    = GraphImageHandle{kGraphId, 1},
                 .load     = LoadOp::LOAD,
                 .store    = StoreOp::STORE,
                 .clear    = 1.f,
                 .readOnly = readOnlyDepth,
            };
            data.passes.push_back(std::move(p2));
        }
        data.imageExports.push_back(GraphImageHandle{kGraphId, 0});

        FrozenFrameGraph g(kGraphId, std::move(data));
        const auto       analyzed = AnalyzeFrameGraph(g);
        ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed))
            << (std::holds_alternative<FrameError>(analyzed) ? std::get<FrameError>(analyzed).message : "");

        RenderPassMergePolicy policy;
        policy.allowSubpassMerge = true;
        const auto planned = PlanRenderPasses(g.GetData(), std::get<FrameGraphAnalysis>(analyzed), policy);
        ASSERT_TRUE(std::holds_alternative<RenderPassPlan>(planned));
        const auto &plan = std::get<RenderPassPlan>(planned);
        // Pass 1 (samples sceneDepth) and Pass 2 (attaches sceneDepth) must NOT merge into the same RenderPass.
        EXPECT_EQ(plan.renderPasses.size(), 3u) << "readOnlyDepth=" << readOnlyDepth;
    }
}
