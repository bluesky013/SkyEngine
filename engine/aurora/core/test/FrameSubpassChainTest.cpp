#include "graph/FrameGraphBuilder.h"

#include <aurora/renderer/FrameSubpassChain.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/rhi/Device.h>
#include <aurora/rhi/Shader.h>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::aurora;

namespace {

    struct FakeShader final : Shader {
        ShaderReflection reflection;
        FakeShader() = default;
        bool InitTable()
        {
            std::string error;
            return BuildShaderParameterTable(reflection, 1, {}, parameters, error);
        }
        Device                 *GetDevice() const noexcept override { return nullptr; }
        const ShaderReflection &GetReflection() const noexcept override { return reflection; }
    };

    struct MockSubpassBuildContext final : FrameGraphBuildContext {
        FrameGraphBuilder &builder;
        DeviceCapability   caps;
        FrameBuildInputs   inputs;

        MockSubpassBuildContext(FrameGraphBuilder &b, DeviceCapability c) : builder(b), caps(c) {}

        const FrameBuildInputs &GetInputs() const override { return inputs; }
        DeviceCapability        GetDeviceCapability() const noexcept override { return caps; }
        std::optional<Image::Descriptor> GetImageDescriptor(GraphImageHandle image) const noexcept override
        {
            return builder.GetImageDescriptor(image);
        }
        bool IsTransientImage(GraphImageHandle image) const noexcept override { return builder.IsTransientImage(image); }
        std::optional<FrameRenderTarget>            GetOutput(ViewportId) const override { return {}; }
        std::optional<GraphImageHandle>             ResolveViewOutput(ViewOutputRef) const override { return {}; }
        std::optional<GraphImageHandle>             ResolveImage(const RenderResourceKey &) const override { return {}; }
        std::variant<FrameError, ShaderPtr>         CreateShader(const RenderTechniqueData &) override { return FrameError{FrameErrorCode::UNSUPPORTED}; }
        std::variant<FrameError, SamplerPtr>        CreateSampler(const Sampler::Descriptor &) override { return FrameError{FrameErrorCode::UNSUPPORTED}; }
        std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte>, BufferUsageFlags, uint64_t) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        std::variant<FrameError, RasterUniformBinding> WriteUniform(uint32_t, uint32_t, std::span<const std::byte>, ShaderResourceType) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        std::variant<FrameError, std::vector<ResolvedRasterDraw>> ResolveDraws(Name, Rect2D, PreparedDrawList, const ShaderVariant *) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &d) override { return builder.CreateTransient(d); }
        std::variant<FrameError, GraphImageHandle>  CreateImage(const Image::Descriptor &d) override { return builder.CreateTransient(d); }
        FrameOperationResult                        Copy(BufferCopyPass p) override { return builder.Copy(std::move(p)); }
        FrameOperationResult                        Copy(BufferImageCopyPass p) override { return builder.Copy(std::move(p)); }
        FrameOperationResult                        Raster(FrameRasterPass p) override { return builder.Raster(std::move(p)); }
        FrameOperationResult                        Compute(FrameComputePass p) override { return builder.Compute(std::move(p)); }
        FrameOperationResult                        Custom(FrameCustomPass p) override { return builder.Custom(std::move(p)); }
        FrameOperationResult                        ClearImage(ClearImagePass p) override { return builder.ClearImage(std::move(p)); }
        FrameOperationResult                        Export(GraphBufferExport e) override { return builder.Export(e); }
        FrameOperationResult                        Export(GraphImageHandle h) override { return builder.Export(h); }
    };

    ShaderResource MakeFetchRes(const char *name, uint32_t set, uint32_t binding, bool tileLocal, uint32_t inputSlot, uint32_t components = 4)
    {
        ShaderResource r;
        r.name                   = name;
        r.declarationOwner       = "test/subpass";
        r.type                   = tileLocal ? ShaderResourceType::INPUT_ATTACHMENT : ShaderResourceType::SAMPLED_IMAGE;
        r.set                    = set;
        r.binding                = binding;
        r.count                  = 1;
        r.access                 = ShaderResourceAccess::READ_ONLY;
        r.stages                 = ShaderStageFlags(ShaderStageFlagBit::FS);
        r.texture.dimension      = ShaderTextureDimension::D2;
        r.texture.arrayed        = false;
        r.texture.multisampled   = false;
        r.texture.scalarType     = ShaderScalarType::FLOAT;
        r.texture.components     = components;
        r.inputAttachmentIndex   = tileLocal ? inputSlot : UINT32_MAX;
        return r;
    }

    ShaderPtr MakeShader(std::vector<ShaderResource> resources)
    {
        auto *raw                       = new FakeShader();
        raw->reflection.protocolVersion = ShaderReflection::kProtocolVersion;
        raw->reflection.complete        = true;
        raw->reflection.kind            = ShaderReflectionKind::PROGRAM;
        raw->reflection.stages          = ShaderStageFlags(ShaderStageFlagBit::VS) | ShaderStageFlags(ShaderStageFlagBit::FS);
        raw->reflection.bindingModel    = ShaderBindingModel::VULKAN_DESCRIPTORS;
        for (const auto &r : resources) {
            ShaderNativeBinding nb{};
            nb.set      = r.set;
            nb.binding  = r.binding;
            nb.stage    = ShaderStageFlagBit::FS;
            nb.index    = r.binding;
            nb.category = ShaderNativeCategory::DESCRIPTOR;
            nb.space    = r.set;
            nb.count    = 1;
            raw->reflection.nativeBindings.push_back(nb);
        }
        raw->reflection.resources       = resources;
        raw->reflection.declarations    = std::move(resources);
        EXPECT_TRUE(raw->InitTable());
        return ShaderPtr(raw);
    }

    Image::Descriptor TransientColorDesc(PixelFormat format = PixelFormat::RGBA8_UNORM)
    {
        Image::Descriptor d;
        d.format = format;
        d.extent = {64, 64, 1};
        d.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
        return d;
    }

    Image::Descriptor TransientDepthDesc()
    {
        Image::Descriptor d;
        d.format = PixelFormat::D32;
        d.extent = {64, 64, 1};
        d.usage  = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
        return d;
    }

} // namespace

TEST(FrameSubpassChainTest, UnifiedChainLowersToTileSubpassesOnVulkanAndAppleMetal)
{
    for (const bool isAppleMetal : {false, true}) {
        SCOPED_TRACE(isAppleMetal ? "AppleMetal" : "VulkanTBDR");
        FrameGraphBuilder builder;
        DeviceCapability  caps;
        caps.supportsMemoryless                = true;
        caps.supportsTileLocalRead             = true;
        caps.supportsDepthTileLocalRead        = !isAppleMetal;
        caps.tileLocalReadRequiresAlignedSlots = isAppleMetal;
        caps.maxTileColorBytesPerPixel         = isAppleMetal ? 64u : 0u;
        MockSubpassBuildContext ctx(builder, caps);

        const auto albedo = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc()));
        const auto normal = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc()));
        const auto depth  = std::get<GraphImageHandle>(ctx.CreateImage(TransientDepthDesc()));
        const auto hdr    = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc(PixelFormat::RGBA16_SFLOAT)));
        const auto output = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc()));

        // Shared PassResourceBindings schema (declared once as SAMPLED_IMAGE; dual-mode compatible with INPUT_ATTACHMENT).
        ShaderReflection lightingSchema;
        lightingSchema.resources    = {MakeFetchRes("gAlbedo", 1, 0, false, 0), MakeFetchRes("gNormal", 1, 1, false, 1),
                                       MakeFetchRes("gDepth", 1, 2, false, 2, 1)};
        lightingSchema.declarations = lightingSchema.resources;

        ShaderReflection fogSchema;
        fogSchema.resources    = {MakeFetchRes("gHdr", 1, 0, false, 2)};
        fogSchema.declarations = fogSchema.resources;

        ShaderReflection toneSchema;
        toneSchema.resources    = {MakeFetchRes("gHdr", 1, 0, false, 2)};
        toneSchema.declarations = toneSchema.resources;

        const auto gbufShader = MakeShader({});
        const auto lightShader = MakeShader({MakeFetchRes("gAlbedo", 1, 0, caps.supportsTileLocalRead, 0),
                                             MakeFetchRes("gNormal", 1, 1, caps.supportsTileLocalRead, 1),
                                             MakeFetchRes("gDepth", 1, 2, caps.supportsDepthTileLocalRead, 2,
                                                          caps.supportsDepthTileLocalRead ? 4u : 1u)});
        const auto fogShader   = MakeShader({MakeFetchRes("gHdr", 1, 0, caps.supportsTileLocalRead, 2)});
        const auto toneShader  = MakeShader({MakeFetchRes("gHdr", 1, 0, caps.supportsTileLocalRead, 2)});

        PassResourceBindings lightBindings(lightingSchema);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(lightBindings.Fetch(Name("gAlbedo"), albedo)));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(lightBindings.Fetch(Name("gNormal"), normal)));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(lightBindings.Fetch(Name("gDepth"), depth)));

        PassResourceBindings fogBindings(fogSchema);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(fogBindings.Fetch(Name("gHdr"), hdr)));

        PassResourceBindings toneBindings(toneSchema);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(toneBindings.Fetch(Name("gHdr"), hdr)));

        FrameSubpassChain chain(ctx);
        // Subpass 0: GBuffer (Append albedo@0, normal@1, Depth)
        chain.Append(albedo).Append(normal).Depth(depth).Draw(RasterDraw{gbufShader, {}, {3, 1, 0, 0}, {}});
        // Subpass 1: Lighting (Fetch albedo, normal, depth -> Append hdr@2)
        const PassResourceBindings *lightGroups[]{&lightBindings};
        chain.Fetch(albedo).Fetch(normal).Fetch(depth).Append(hdr).Fullscreen(RasterDraw{lightShader, {}, {3, 1, 0, 0}, {}}, lightGroups);
        // Subpass 2: Fog (Fetch hdr + Append hdr = Read-Write at slot 2)
        const PassResourceBindings *fogGroups[]{&fogBindings};
        chain.Fetch(hdr).Append(hdr).Fullscreen(RasterDraw{fogShader, {}, {3, 1, 0, 0}, {}}, fogGroups);
        // Subpass 3: ToneMap (Fetch hdr -> Append output@3)
        const PassResourceBindings *toneGroups[]{&toneBindings};
        chain.Fetch(hdr).Append(output).Fullscreen(RasterDraw{toneShader, {}, {3, 1, 0, 0}, {}}, toneGroups);

        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(chain.End()));
        EXPECT_EQ(chain.GetEmittedSubpassCount(), 4u);
        EXPECT_EQ(chain.GetColorSlot(albedo), 0u);
        EXPECT_EQ(chain.GetColorSlot(normal), 1u);
        EXPECT_EQ(chain.GetColorSlot(hdr), 2u);
        EXPECT_EQ(chain.GetColorSlot(output), 3u);
        EXPECT_EQ(chain.Resolve(hdr), hdr); // In-place on TBDR; no Ping-Pong redirect.

        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(ctx.Export(chain.Resolve(output))));
        auto frozen = builder.Freeze();
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
        const auto &graph    = *std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
        const auto  analysis = AnalyzeFrameGraph(graph);
        ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analysis)) << std::get<FrameError>(analysis).message;

        const auto &data = graph.GetData();
        ASSERT_EQ(data.passes.size(), 4u);
        const auto &p1 = std::get<FrameRasterPass>(data.passes[1]);
        const auto &p2 = std::get<FrameRasterPass>(data.passes[2]);
        const auto &p3 = std::get<FrameRasterPass>(data.passes[3]);
        EXPECT_EQ(p1.colors[0].slot, 2u);
        EXPECT_EQ(p1.inputAttachments.size(), isAppleMetal ? 2u : 3u);
        EXPECT_TRUE(HasColorLocalRead(p2));
        EXPECT_EQ(p2.colors[0].load, LoadOp::LOAD);
        EXPECT_EQ(p2.colors[0].slot, 2u);
        EXPECT_EQ(p3.colors[0].slot, 3u);
    }
}

TEST(FrameSubpassChainTest, NonTbdrFallbackLowersFetchToSampledAndFetchAppendToZeroCopyPingPong)
{
    FrameGraphBuilder builder;
    DeviceCapability  dxCaps; // All TBDR capabilities false (DX12 / Intel Metal / non-local-read DynamicRendering).
    MockSubpassBuildContext ctx(builder, dxCaps);

    const auto albedo = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc()));
    const auto normal = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc()));
    const auto hdr    = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc(PixelFormat::RGBA16_SFLOAT)));
    const auto output = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc()));

    ShaderReflection lightingSchema;
    lightingSchema.resources    = {MakeFetchRes("gAlbedo", 1, 0, false, 0), MakeFetchRes("gNormal", 1, 1, false, 1)};
    lightingSchema.declarations = lightingSchema.resources;
    ShaderReflection singleHdrSchema;
    singleHdrSchema.resources    = {MakeFetchRes("gHdr", 1, 0, false, 2)};
    singleHdrSchema.declarations = singleHdrSchema.resources;

    const auto gbufShader  = MakeShader({});
    const auto lightShader = MakeShader(lightingSchema.resources);
    const auto fogShader   = MakeShader(singleHdrSchema.resources);
    const auto toneShader  = MakeShader(singleHdrSchema.resources);

    PassResourceBindings lightBindings(lightingSchema);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(lightBindings.Fetch(Name("gAlbedo"), albedo)));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(lightBindings.Fetch(Name("gNormal"), normal)));
    PassResourceBindings fogBindings(singleHdrSchema);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(fogBindings.Fetch(Name("gHdr"), hdr)));
    PassResourceBindings toneBindings(singleHdrSchema);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(toneBindings.Fetch(Name("gHdr"), hdr)));

    // Exact same chain authoring code as TBDR!
    FrameSubpassChain chain(ctx);
    chain.Append(albedo).Append(normal).Draw(RasterDraw{gbufShader, {}, {3, 1, 0, 0}, {}});
    const PassResourceBindings *lightGroups[]{&lightBindings};
    chain.Fetch(albedo).Fetch(normal).Append(hdr).Fullscreen(RasterDraw{lightShader, {}, {3, 1, 0, 0}, {}}, lightGroups);
    const PassResourceBindings *fogGroups[]{&fogBindings};
    chain.Fetch(hdr).Append(hdr).Fullscreen(RasterDraw{fogShader, {}, {3, 1, 0, 0}, {}}, fogGroups);
    const PassResourceBindings *toneGroups[]{&toneBindings};
    chain.Fetch(hdr).Append(output).Fullscreen(RasterDraw{toneShader, {}, {3, 1, 0, 0}, {}}, toneGroups);

    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(chain.End()));
    EXPECT_EQ(chain.GetEmittedSubpassCount(), 4u);
    const auto redirectedHdr = chain.Resolve(hdr);
    EXPECT_NE(redirectedHdr, hdr); // Ping-Pong transient allocated automatically for Fetch+Append!

    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(ctx.Export(chain.Resolve(output))));
    auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &graph    = *std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    const auto  analysis = AnalyzeFrameGraph(graph);
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analysis)) << std::get<FrameError>(analysis).message;

    const auto &data = graph.GetData();
    ASSERT_EQ(data.passes.size(), 4u);
    for (uint32_t i = 0; i < 4; ++i) {
        const auto &rp = std::get<FrameRasterPass>(data.passes[i]);
        EXPECT_TRUE(rp.inputAttachments.empty());
        EXPECT_FALSE(HasColorLocalRead(rp));
        for (uint32_t c = 0; c < rp.colors.size(); ++c)
            EXPECT_EQ(rp.colors[c].slot, c); // Dense fallback SV_Target slots.
    }
    const auto &fogPass  = std::get<FrameRasterPass>(data.passes[2]);
    const auto &tonePass = std::get<FrameRasterPass>(data.passes[3]);
    EXPECT_EQ(fogPass.colors[0].image, redirectedHdr);
    EXPECT_EQ(ResolveRasterBindings(fogPass.draws[0]).images[0].image, hdr);
    EXPECT_EQ(ResolveRasterBindings(tonePass.draws[0]).images[0].image, redirectedHdr);
}

TEST(FrameSubpassChainTest, RejectsInvalidFetchAppendCombinationsExplicitly)
{
    // Non-TBDR partial-screen (non-fullscreen) Fetch+Append is explicitly rejected instead of corrupting pixels.
    {
        FrameGraphBuilder       builder;
        DeviceCapability        dxCaps;
        MockSubpassBuildContext ctx(builder, dxCaps);
        const auto              hdr    = std::get<GraphImageHandle>(ctx.CreateImage(TransientColorDesc()));
        const auto              shader = MakeShader({MakeFetchRes("gHdr", 1, 0, false, 0)});
        ShaderReflection        schema;
        schema.resources    = {MakeFetchRes("gHdr", 1, 0, false, 0)};
        schema.declarations = schema.resources;
        PassResourceBindings bindings(schema);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(bindings.Fetch(Name("gHdr"), hdr)));
        const PassResourceBindings *groups[]{&bindings};

        FrameSubpassChain chain(ctx);
        chain.Append(hdr).Draw(RasterDraw{MakeShader({}), {}, {3, 1, 0, 0}, {}});
        chain.Fetch(hdr).Append(hdr).Draw(RasterDraw{shader, {}, {3, 1, 0, 0}, {}}, groups);
        const auto res = chain.End();
        ASSERT_TRUE(std::holds_alternative<FrameError>(res));
        EXPECT_EQ(std::get<FrameError>(res).code, FrameErrorCode::UNSUPPORTED);
    }
    // Fetching a writable depth attachment in the same subpass is rejected.
    {
        FrameGraphBuilder builder;
        DeviceCapability  vkCaps;
        vkCaps.supportsTileLocalRead      = true;
        vkCaps.supportsDepthTileLocalRead = true;
        MockSubpassBuildContext ctx(builder, vkCaps);
        const auto              depth = std::get<GraphImageHandle>(ctx.CreateImage(TransientDepthDesc()));
        FrameSubpassChain       chain(ctx);
        chain.Depth(depth, LoadOp::LOAD).Fetch(depth).Draw(RasterDraw{MakeShader({}), {}, {3, 1, 0, 0}, {}});
        const auto res = chain.End();
        ASSERT_TRUE(std::holds_alternative<FrameError>(res));
        EXPECT_EQ(std::get<FrameError>(res).code, FrameErrorCode::INVALID_ARGUMENT);
    }
}
