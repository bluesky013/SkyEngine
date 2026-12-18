#include <aurora/rdg/FrameBindings.h>
#include <gtest/gtest.h>

using namespace sky::aurora;

namespace {
    class AnalysisBuffer final : public Buffer {
    public:
        explicit AnalysisBuffer(BufferUsageFlags usage, uint64_t size = 64) : descriptor{size, usage, MemoryType::GPU_ONLY}
        {
        }
        uint64_t GetSize() const override
        {
            return descriptor.size;
        }
        const Descriptor &GetDescriptor() const noexcept override
        {
            return descriptor;
        }

    private:
        const Descriptor descriptor;
    };
    class AnalysisShader final : public Shader {
    public:
        explicit AnalysisShader(ShaderReflection reflection) : reflection(std::move(reflection))
        {
        }
        const ShaderReflection &GetReflection() const override
        {
            return reflection;
        }

    private:
        const ShaderReflection reflection;
    };
    class AnalysisCustomEncoder final : public FrameCustomPassEncoder {
    public:
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            return FrameOperationComplete{};
        }
    };
    class AnalysisSampler final : public Sampler {
    public:
        explicit AnalysisSampler(Descriptor descriptor) : descriptor(descriptor)
        {
        }
        const Descriptor *GetDescriptor() const noexcept override
        {
            return &descriptor;
        }

    private:
        Descriptor descriptor;
    };
    ShaderPtr UniformShader(ShaderStageFlags stages)
    {
        ShaderReflection reflection;
        ShaderResource   resource;
        resource.name             = "Constants";
        resource.set              = 0;
        resource.binding          = 0;
        resource.count            = 1;
        resource.type             = ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
        resource.access           = ShaderResourceAccess::READ_ONLY;
        resource.stages           = stages;
        resource.declarationOwner = "rhi-test/framegraph-analysis";
        reflection.resources.push_back(resource);
        reflection.declarations.push_back(resource);
        ShaderBlockLayout block;
        block.name       = "Constants";
        block.structName = "ConstantsData";
        block.set        = 0;
        block.binding    = 0;
        block.size       = 16;
        block.alignment  = 16;
        ShaderBlockMember member;
        member.name       = "value";
        member.size       = 16;
        member.alignment  = 16;
        member.scalarType = ShaderScalarType::FLOAT;
        member.kind       = ShaderTypeKind::VECTOR;
        member.cols       = 4;
        block.members.push_back(member);
        reflection.blocks.push_back(block);
        reflection.declaredBlocks.push_back(block);
        if (stages.TestBit(ShaderStageFlagBit::CS))
            reflection.threadGroupSize[0] = reflection.threadGroupSize[1] = reflection.threadGroupSize[2] = 1;
        return ShaderPtr(new AnalysisShader(std::move(reflection)));
    }
    ShaderPtr RasterStorageShader()
    {
        ShaderReflection reflection;
        ShaderResource   resource;
        resource.name             = "Storage";
        resource.set              = 0;
        resource.binding          = 0;
        resource.count            = 1;
        resource.type             = ShaderResourceType::STORAGE_BUFFER;
        resource.access           = ShaderResourceAccess::READ_ONLY;
        resource.stages           = ShaderStageFlagBit::VS | ShaderStageFlagBit::FS;
        resource.bufferKind       = ShaderBufferKind::STRUCTURED;
        resource.elementStride    = 16;
        resource.declarationOwner = "rhi-test/framegraph-analysis";
        reflection.resources.push_back(resource);
        reflection.declarations.push_back(resource);
        return ShaderPtr(new AnalysisShader(std::move(reflection)));
    }
    FrameGraphImage ColorTarget()
    {
        FrameGraphImage color;
        color.transient         = true;
        color.final             = ImageLayout::GENERAL;
        color.descriptor.format = PixelFormat::RGBA8_UNORM;
        color.descriptor.extent = {8, 8, 1};
        color.descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET;
        color.descriptor.memory = MemoryType::GPU_ONLY;
        return color;
    }
    FrameGraphData SamplingFormatGraph(bool                                      compute,
                                       ShaderStageFlags                          imageStages,
                                       const std::optional<Sampler::Descriptor> &sampler,
                                       ShaderStageFlags                          samplerStages,
                                       bool                                      scalar = false)
    {
        FrameGraphData data;
        data.images.push_back(ColorTarget());
        auto source              = ColorTarget();
        source.descriptor.format = scalar ? PixelFormat::R32_SFLOAT : PixelFormat::RGBA32_SFLOAT;
        source.descriptor.usage |= ImageUsageFlagBit::SAMPLED;
        data.images.push_back(source);
        FrameRasterPass initialize;
        initialize.color = {1, 1};
        data.passes.push_back(initialize);

        ShaderReflection reflection;
        ShaderResource   image;
        image.name    = "Source";
        image.type    = ShaderResourceType::SAMPLED_IMAGE;
        image.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, scalar ? 1u : 4u};
        image.stages  = imageStages;
        reflection.resources.push_back(image);
        if (sampler) {
            ShaderResource resource;
            resource.name    = "Sampler";
            resource.binding = 1;
            resource.type    = ShaderResourceType::SAMPLER;
            resource.sampler = ShaderSamplerType::REGULAR;
            resource.stages  = samplerStages;
            reflection.resources.push_back(resource);
        }
        reflection.declarations = reflection.resources;
        if (compute) {
            reflection.threadGroupSize[0] = reflection.threadGroupSize[1] = reflection.threadGroupSize[2] = 1;
            FrameComputePass pass;
            pass.shader     = ShaderPtr(new AnalysisShader(std::move(reflection)));
            pass.sideEffect = true;
            ComputeBindingDraft bindings;
            bindings.images.push_back({0, 0, {1, 1}, {}});
            if (sampler)
                bindings.samplers.push_back({0, 1, SamplerPtr(new AnalysisSampler(*sampler))});
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, std::move(bindings))));
            data.passes.push_back(std::move(pass));
        } else {
            RasterDraw draw;
            draw.shader         = ShaderPtr(new AnalysisShader(std::move(reflection)));
            draw.command        = {3, 1, 0, 0};
            draw.scissor.extent = {8, 8};
            RasterBindingDraft bindings;
            bindings.images.push_back({0, 0, {1, 1}, {}});
            if (sampler)
                bindings.samplers.push_back({0, 1, SamplerPtr(new AnalysisSampler(*sampler))});
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
            FrameRasterPass pass;
            pass.color      = {1, 0};
            pass.sideEffect = true;
            pass.draws.push_back(std::move(draw));
            data.passes.push_back(std::move(pass));
        }
        return data;
    }
} // namespace

TEST(FrameFormatFeatures, BlendRequirementFollowsLiveDrawStateInsteadOfAttachmentUsage)
{
    FrameGraphData data;
    auto           target    = ColorTarget();
    target.descriptor.format = PixelFormat::RGBA32_SFLOAT;
    data.images.push_back(target);
    FrameRasterPass pass;
    pass.color      = {1, 0};
    pass.sideEffect = true;
    RasterDraw draw;
    draw.shader         = ShaderPtr(new AnalysisShader(ShaderReflection{}));
    draw.command        = {3, 1, 0, 0};
    draw.scissor.extent = {8, 8};
    pass.draws.push_back(draw);
    data.passes.push_back(pass);
    const auto noBlend  = [](PixelFormat) { return PixelFormatFeatureFlags(PixelFormatFeatureFlagBit::COLOR); };
    auto       analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    EXPECT_FALSE(ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), noBlend));

    std::get<FrameRasterPass>(data.passes[0]).draws[0].blend.blendEn = true;
    analyzed                                                         = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    const auto rejected = ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), noBlend);
    ASSERT_TRUE(rejected);
    EXPECT_EQ(rejected->code, FrameErrorCode::UNSUPPORTED);
    EXPECT_FALSE(ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed),
                                             [](PixelFormat) { return PixelFormatFeatureFlagBit::COLOR | PixelFormatFeatureFlagBit::BLEND; }));

    std::get<FrameRasterPass>(data.passes[0]).sideEffect = false;
    analyzed                                             = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    EXPECT_TRUE(std::get<FrameGraphAnalysis>(analyzed).livePasses.empty());
    EXPECT_FALSE(ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), noBlend));
}

TEST(FrameFormatFeatures, Float32FilteringRequiresAnActiveOverlappingStageSampler)
{
    Sampler::Descriptor nearest;
    nearest.minFilter = nearest.magFilter = Filter::NEAREST;
    nearest.mipmapMode                    = MipFilter::NEAREST;
    const auto noFilter                   = [](PixelFormat) { return PixelFormatFeatureFlagBit::COLOR | PixelFormatFeatureFlagBit::SAMPLE; };
    for (const bool compute : {false, true}) {
        const ShaderStageFlags stage = compute ? ShaderStageFlagBit::CS : ShaderStageFlagBit::FS;
        for (const auto sampler : {std::optional<Sampler::Descriptor>{}, std::optional{nearest}}) {
            const auto data     = SamplingFormatGraph(compute, stage, sampler, stage);
            const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
            ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
            EXPECT_FALSE(ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), noFilter));
        }
        for (uint32_t mode = 0; mode < 4; ++mode) {
            auto filtered = nearest;
            if (mode == 0)
                filtered.minFilter = Filter::LINEAR;
            else if (mode == 1)
                filtered.magFilter = Filter::LINEAR;
            else if (mode == 2)
                filtered.mipmapMode = MipFilter::LINEAR;
            else
                filtered.anisotropyEnable = true;
            const auto data     = SamplingFormatGraph(compute, stage, filtered, stage);
            const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
            ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
            const auto rejected = ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), noFilter);
            ASSERT_TRUE(rejected);
            EXPECT_EQ(rejected->code, FrameErrorCode::UNSUPPORTED);
            EXPECT_FALSE(ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), [](PixelFormat) {
                return PixelFormatFeatureFlagBit::COLOR | PixelFormatFeatureFlagBit::SAMPLE | PixelFormatFeatureFlagBit::SAMPLE_FILTER;
            }));
        }
    }
    const auto data     = SamplingFormatGraph(false, ShaderStageFlagBit::VS, Sampler::Descriptor{}, ShaderStageFlagBit::FS);
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    EXPECT_FALSE(ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), noFilter));
    auto otherFormat                        = SamplingFormatGraph(false, ShaderStageFlagBit::FS, Sampler::Descriptor{}, ShaderStageFlagBit::FS);
    otherFormat.images[1].descriptor.format = PixelFormat::RGBA16_SFLOAT;
    const auto otherAnalysis                = AnalyzeFrameGraph(FrozenFrameGraph(1, otherFormat));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(otherAnalysis));
    EXPECT_FALSE(ValidateFrameFormatFeatures(otherFormat, std::get<FrameGraphAnalysis>(otherAnalysis), noFilter));
}

TEST(FrameResourceUses, Float32ImagesPreserveSixteenByteCopyRangesAndRejectMsaa)
{
    FrameGraphData data;
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_SRC)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_DST)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, false});
    auto image              = ColorTarget();
    image.descriptor.format = PixelFormat::RGBA32_SFLOAT;
    image.descriptor.extent = {2, 2, 1};
    image.descriptor.usage |= ImageUsageFlagBit::TRANSFER_SRC | ImageUsageFlagBit::TRANSFER_DST | ImageUsageFlagBit::SAMPLED;
    data.images.push_back(image);
    BufferImageCopyPass copy;
    copy.buffer             = {1, 0};
    copy.image              = {1, 0};
    copy.region.imageExtent = {2, 2, 1};
    copy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
    data.passes.push_back(copy);
    copy.buffer    = {1, 1};
    copy.direction = ImageCopyDirection::IMAGE_TO_BUFFER;
    data.passes.push_back(copy);
    data.exports.push_back({{1, 1}, 0, 64});
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    const auto &uses = std::get<FrameGraphAnalysis>(analyzed).passResourceUses;
    ASSERT_EQ(uses.size(), 2u);
    for (const auto &pass : uses) {
        ASSERT_EQ(pass.buffers.size(), 1u);
        EXPECT_EQ(pass.buffers[0].range.size, 64u);
    }
    EXPECT_TRUE(std::holds_alternative<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView({}, image.descriptor)));
    EXPECT_TRUE(std::holds_alternative<RasterImageView>(ResolveRasterImageView({}, image.descriptor)));
    for (const bool paddedPitch : {false, true}) {
        auto  invalid = data;
        auto &region  = std::get<BufferImageCopyPass>(invalid.passes[0]).region;
        if (paddedPitch)
            region.bufferRowLength = 3;
        else {
            region.bufferOffset      = 4;
            region.imageExtent.width = 1;
        }
        const auto rejected = AnalyzeFrameGraph(FrozenFrameGraph(1, std::move(invalid)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(rejected));
        EXPECT_EQ(std::get<FrameError>(rejected).code, FrameErrorCode::COMPILE_FAILED);
        EXPECT_EQ(std::get<FrameError>(rejected).message,
                  paddedPitch ? "pass=0: Invalid image copy buffer range/alignment buffer=0 graph=1 offset=0 size=80"
                              : "pass=0: Invalid image copy buffer range/alignment buffer=0 graph=1 offset=4 size=32");
    }
    image.descriptor.samples = SampleCount::X2;
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveRasterAttachmentView({}, image.descriptor)));
}

TEST(FrameFormatFeatures, ScalarHistoryLoadNeedsNoFilterAndLinearSamplingChecksCapabilities)
{
    for (const bool linear : {false, true}) {
        Sampler::Descriptor sampler;
        sampler.minFilter = sampler.magFilter = Filter::LINEAR;
        auto data = SamplingFormatGraph(false, ShaderStageFlagBit::FS, linear ? std::optional{sampler} : std::nullopt, ShaderStageFlagBit::FS, true);
        const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
        ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
        const auto error = ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), [](PixelFormat) {
            return PixelFormatFeatureFlagBit::SAMPLE | PixelFormatFeatureFlagBit::COLOR;
        });
        EXPECT_EQ(bool(error), linear);
    }
}

TEST(FrameResourceUses, ScalarFloatHistorySupportsAttachmentSamplingAndFourByteCopies)
{
    FrameGraphData data;
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_DST, 16)), 16, CopyBufferState::COMMON, CopyBufferState::COMMON, false});
    auto image              = ColorTarget();
    image.descriptor.format = PixelFormat::R32_SFLOAT;
    image.descriptor.extent = {2, 2, 1};
    image.descriptor.usage |= ImageUsageFlagBit::TRANSFER_SRC | ImageUsageFlagBit::SAMPLED;
    data.images.push_back(image);
    FrameRasterPass clear;
    clear.color = {1, 0};
    data.passes.push_back(clear);
    BufferImageCopyPass copy;
    copy.buffer             = {1, 0};
    copy.image              = {1, 0};
    copy.direction          = ImageCopyDirection::IMAGE_TO_BUFFER;
    copy.region.imageExtent = {2, 2, 1};
    copy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
    data.passes.push_back(copy);
    data.exports.push_back({{1, 0}, 0, 16});
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    const auto &uses = std::get<FrameGraphAnalysis>(analyzed).passResourceUses;
    ASSERT_EQ(uses.size(), 2u);
    ASSERT_EQ(uses[1].buffers.size(), 1u);
    EXPECT_EQ(uses[1].buffers[0].range.size, 16u);
    EXPECT_TRUE(std::holds_alternative<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView({}, image.descriptor)));
    EXPECT_TRUE(std::holds_alternative<RasterImageView>(ResolveRasterImageView({}, image.descriptor)));
    image.descriptor.samples = SampleCount::X2;
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveRasterAttachmentView({}, image.descriptor)));
}

TEST(FrameResourceUses, ScalarFloatComputeImagesRejectMismatchedShaderTypes)
{
    for (const bool storage : {false, true}) {
        for (const auto scalar : {ShaderScalarType::FLOAT, ShaderScalarType::INT, ShaderScalarType::UINT, ShaderScalarType::UNKNOWN}) {
            for (const uint32_t components : {0u, 1u, 4u}) {
                auto  data                  = SamplingFormatGraph(true, ShaderStageFlagBit::CS, std::nullopt, ShaderStageFlagBit::CS, true);
                auto &pass                  = std::get<FrameComputePass>(data.passes.back());
                auto  bindings              = ResolveComputeBindings(pass);
                auto  reflection            = pass.shader->GetReflection();
                auto &resource              = reflection.resources.front();
                resource.texture.scalarType = scalar;
                resource.texture.components = components;
                if (storage) {
                    data.images[1].descriptor.usage |= ImageUsageFlagBit::STORAGE;
                    resource.type                  = ShaderResourceType::STORAGE_IMAGE;
                    resource.access                = ShaderResourceAccess::READ_WRITE;
                    bindings.images.front().kind   = FrameImageBindingKind::STORAGE;
                    bindings.images.front().access = FrameAccessMode::WRITE;
                }
                reflection.declarations = reflection.resources;
                pass.shader             = ShaderPtr(new AnalysisShader(std::move(reflection)));
                ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, std::move(bindings))));
                const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
                EXPECT_EQ(std::holds_alternative<FrameGraphAnalysis>(analyzed), scalar == ShaderScalarType::FLOAT && components == 1)
                    << "storage=" << storage << " scalar=" << static_cast<uint32_t>(scalar) << " components=" << components;
            }
        }
    }
}

TEST(FrameResourceUses, EffectiveRangesStagesAndCustomOrderAreCompileLocal)
{
    FrameGraphData   data;
    FrameGraphBuffer buffer;
    buffer.buffer            = BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::UNIFORM));
    buffer.size              = 64;
    buffer.initializedRanges = {{16, 16}};
    data.buffers.push_back(buffer);
    FrameComputePass pass;
    pass.shader     = UniformShader(ShaderStageFlagBit::CS);
    pass.sideEffect = true;
    ComputeBindingDraft bindings;
    bindings.buffers = {{0, 0, {{1, 0}, 0, 16}, 16, FrameAccessMode::READ}};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, std::move(bindings))));
    data.passes.push_back(pass);
    const auto compute = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(compute));
    const auto &uses = std::get<FrameGraphAnalysis>(compute).passResourceUses[0].buffers;
    ASSERT_EQ(uses.size(), 1u);
    EXPECT_EQ(uses[0].range.offset, 16u);
    EXPECT_EQ(uses[0].range.size, 16u);
    EXPECT_EQ(uses[0].kind, FrameBufferUseKind::UNIFORM);
    EXPECT_EQ(uses[0].access, FrameAccessMode::READ);
    EXPECT_EQ(uses[0].stages, ShaderStageFlags(ShaderStageFlagBit::CS));
    EXPECT_EQ(ResolveComputeBindings(pass).buffers[0].range.offset, 0u);

    data.buffers[0].initializedRanges.clear();
    data.buffers[0].initialized = true;
    data.buffers.push_back({BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::UNIFORM)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    FrameCustomPass custom;
    custom.encoder      = std::make_shared<AnalysisCustomEncoder>();
    custom.sideEffect   = true;
    custom.buffers      = {{0, 9, {{1, 1}, 8, 16}, 0, FrameAccessMode::READ, FrameBufferBindingKind::UNIFORM},
                           {0, 1, {{1, 0}, 32, 16}, 0, FrameAccessMode::READ, FrameBufferBindingKind::UNIFORM}};
    data.passes[0]      = custom;
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    const auto &ordered = std::get<FrameGraphAnalysis>(analyzed).passResourceUses[0].buffers;
    ASSERT_EQ(ordered.size(), 2u);
    EXPECT_EQ(ordered[0].range.buffer.index, 1u);
    EXPECT_EQ(ordered[0].range.offset, 8u);
    EXPECT_EQ(ordered[1].range.buffer.index, 0u);
    EXPECT_EQ(ordered[1].range.offset, 32u);
    EXPECT_FALSE(ordered[0].stages);
}

TEST(FrameResourceUses, DeadRasterReflectionIsValidatedBeforeCulling)
{
    for (const bool compute : {false, true}) {
        SCOPED_TRACE(compute);
        FrameGraphData data;
        data.images.push_back(ColorTarget());
        if (compute) {
            FrameComputePass pass;
            pass.shader = UniformShader(ShaderStageFlagBit::CS);
            data.passes.push_back(pass);
        } else {
            FrameRasterPass pass;
            pass.color = {1, 0};
            RasterDraw draw;
            draw.shader  = UniformShader(ShaderStageFlagBit::VS | ShaderStageFlagBit::FS);
            draw.command = {3, 1, 0, 0};
            pass.draws.push_back(draw);
            data.passes.push_back(pass);
        }
        const auto missing = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
        ASSERT_TRUE(std::holds_alternative<FrameError>(missing));
        EXPECT_NE(std::get<FrameError>(missing).message.find("reflection"), std::string::npos);
        ShaderReflection emptyReflection;
        if (compute)
            emptyReflection.threadGroupSize[0] = emptyReflection.threadGroupSize[1] = emptyReflection.threadGroupSize[2] = 1;
        const ShaderPtr empty(new AnalysisShader(std::move(emptyReflection)));
        if (compute)
            std::get<FrameComputePass>(data.passes[0]).shader = empty;
        else
            std::get<FrameRasterPass>(data.passes[0]).draws[0].shader = empty;
        const auto dead = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
        ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(dead));
        const auto &analysis = std::get<FrameGraphAnalysis>(dead);
        EXPECT_TRUE(analysis.livePasses.empty());
        ASSERT_EQ(analysis.passResourceUses.size(), 1u);
        EXPECT_TRUE(analysis.passResourceUses[0].buffers.empty());
        EXPECT_TRUE(analysis.passResourceUses[0].images.empty());
    }
}

TEST(FrameResourceUses, RasterStorageAndVertexReadsKeepTheirProducer)
{
    FrameGraphData   data;
    FrameGraphBuffer storage;
    storage.size = 64;
    storage.transient =
        Buffer::Descriptor{64, BufferUsageFlagBit::TRANSFER_DST | BufferUsageFlagBit::VERTEX | BufferUsageFlagBit::STORAGE, MemoryType::GPU_ONLY};
    data.buffers.push_back(storage);
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_SRC)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    data.passes.push_back(BufferCopyPass{{1, 1}, {1, 0}, 0, 0, 64});
    data.images.push_back(ColorTarget());
    RasterDraw draw;
    draw.shader  = RasterStorageShader();
    draw.command = {3, 1, 0, 0};
    draw.vertices.push_back({{{1, 0}, 0, 24}, 8});
    RasterBindingDraft bindings;
    bindings.storage = {{0, 0, {{1, 0}, 16, 16}, 0}};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
    FrameRasterPass raster;
    raster.color = {1, 0};
    raster.draws.push_back(draw);
    data.passes.push_back(raster);
    data.imageExports.push_back({1, 0});
    const auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(result));
    const auto &analysis = std::get<FrameGraphAnalysis>(result);
    EXPECT_EQ(analysis.livePasses, (std::vector<uint32_t>{0, 1}));
    const auto &uses = analysis.passResourceUses[1].buffers;
    ASSERT_EQ(uses.size(), 2u);
    EXPECT_EQ(uses[0].kind, FrameBufferUseKind::VERTEX);
    EXPECT_EQ(uses[0].range.offset, 0u);
    EXPECT_EQ(uses[0].range.size, 24u);
    EXPECT_EQ(uses[1].kind, FrameBufferUseKind::STORAGE);
    EXPECT_EQ(uses[1].range.offset, 16u);
    EXPECT_EQ(uses[1].range.size, 16u);
    EXPECT_EQ(uses[1].stages, ShaderStageFlags(ShaderStageFlagBit::VS | ShaderStageFlagBit::FS));
    EXPECT_EQ(uses[1].resourceAccess, ShaderResourceAccess::READ_ONLY);
}

TEST(FrameResourceUses, IndirectArgumentsAreReadDependenciesAndRequireInitializedContent)
{
    FrameGraphData data;
    data.buffers.push_back({BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::INDIRECT)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    data.images.push_back(ColorTarget());
    RasterDraw draw;
    draw.shader   = ShaderPtr(new AnalysisShader(ShaderReflection{}));
    draw.indirect = RasterIndirectDraw{{{1, 0}, 0, 64}, 1, 0};
    FrameRasterPass raster;
    raster.color = {1, 0};
    raster.load  = LoadOp::CLEAR;
    raster.draws.push_back(draw);
    data.passes.push_back(raster);
    data.imageExports.push_back({1, 0});
    const auto live = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(live));
    const auto &uses = std::get<FrameGraphAnalysis>(live).passResourceUses[0].buffers;
    ASSERT_EQ(uses.size(), 1u);
    EXPECT_EQ(uses[0].kind, FrameBufferUseKind::INDIRECT);
    EXPECT_EQ(uses[0].access, FrameAccessMode::READ);
    EXPECT_EQ(uses[0].range.size, 64u);

    auto invalid                                                                   = data;
    std::get<FrameRasterPass>(invalid.passes[0]).draws[0].indirect->arguments.size = 12;
    const auto tooSmall                                                            = AnalyzeFrameGraph(FrozenFrameGraph(1, invalid));
    ASSERT_TRUE(std::holds_alternative<FrameError>(tooSmall));

    data.buffers[0].initialized = false;
    const auto undefined        = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(undefined));
    EXPECT_NE(std::get<FrameError>(undefined).message.find("undefined"), std::string::npos);
}

TEST(FrameResourceUses, DispatchSelectsExactlyOneCommandAndReadsIndirectArguments)
{
    FrameGraphData data;
    data.buffers.push_back({BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::INDIRECT)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    ShaderReflection reflection;
    reflection.threadGroupSize[0] = reflection.threadGroupSize[1] = reflection.threadGroupSize[2] = 1;
    FrameComputePass pass;
    pass.shader     = ShaderPtr(new AnalysisShader(std::move(reflection)));
    pass.dispatch   = ComputeIndirectDispatch{{{1, 0}, 0, 64}};
    pass.sideEffect = true;
    data.passes.push_back(pass);
    const auto live = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(live));
    const auto &uses = std::get<FrameGraphAnalysis>(live).passResourceUses[0].buffers;
    ASSERT_EQ(uses.size(), 1u);
    EXPECT_EQ(uses[0].kind, FrameBufferUseKind::INDIRECT);

    pass.dispatch     = CmdDispatch{1, 1, 1};
    data.passes[0]    = pass;
    const auto direct = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(direct));
    EXPECT_TRUE(std::get<FrameGraphAnalysis>(direct).passResourceUses[0].buffers.empty());
    pass.dispatch  = CmdDispatch{0, 1, 1};
    data.passes[0] = pass;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}

TEST(IndirectArgumentLayout, NormalizesPackingAndRejectsInvalidShape)
{
    for (const auto kind : {IndirectCommandKind::DRAW, IndirectCommandKind::DRAW_INDEXED, IndirectCommandKind::DISPATCH}) {
        const auto result = ResolveIndirectArgumentLayout(kind);
        ASSERT_TRUE(std::holds_alternative<IndirectArgumentLayout>(result));
        const auto layout = std::get<IndirectArgumentLayout>(result);
        const auto size   = kind == IndirectCommandKind::DRAW ? 16u : kind == IndirectCommandKind::DRAW_INDEXED ? 20u : 12u;
        EXPECT_EQ(layout.stride, size);
        EXPECT_EQ(layout.size, size);
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveIndirectArgumentLayout(kind, 0)));
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveIndirectArgumentLayout(kind, 1, size - 4)));
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveIndirectArgumentLayout(kind, 1, size + 1)));
    }
    const auto padded = ResolveIndirectArgumentLayout(IndirectCommandKind::DRAW_INDEXED, 3, 32);
    ASSERT_TRUE(std::holds_alternative<IndirectArgumentLayout>(padded));
    EXPECT_EQ(std::get<IndirectArgumentLayout>(padded).size, 84u);
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveIndirectArgumentLayout(IndirectCommandKind::DISPATCH, 2)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveIndirectArgumentLayout(IndirectCommandKind::END)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveIndirectArgumentLayout(static_cast<IndirectCommandKind>(UINT8_MAX))));
    const auto large = ResolveIndirectArgumentLayout(IndirectCommandKind::DRAW, UINT32_MAX, UINT32_MAX - 3);
    ASSERT_TRUE(std::holds_alternative<IndirectArgumentLayout>(large));
    EXPECT_EQ(std::get<IndirectArgumentLayout>(large).size, uint64_t(UINT32_MAX - 1) * (UINT32_MAX - 3) + 16);
}

TEST(FrameResourceUses, RejectsMisalignedIndirectStrideAndInsufficientPaddedRange)
{
    FrameGraphData data;
    data.buffers.push_back({BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::INDIRECT)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    data.images.push_back(ColorTarget());
    RasterDraw draw;
    draw.shader   = ShaderPtr(new AnalysisShader(ShaderReflection{}));
    draw.indirect = RasterIndirectDraw{{{1, 0}, 0, 64}, 2, 17};
    FrameRasterPass raster;
    raster.color = {1, 0};
    raster.load  = LoadOp::CLEAR;
    raster.draws.push_back(draw);
    data.passes.push_back(raster);
    data.imageExports.push_back({1, 0});
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    auto &indirect  = *std::get<FrameRasterPass>(data.passes[0]).draws[0].indirect;
    indirect.stride = 48;
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    indirect.arguments.size = 63;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}

TEST(FrameAnalysisBudget, RawDeclarationsAreChargedAcrossDeadPassesBeforeResolution)
{
    FrameGraphData data;
    data.buffers.push_back({BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::UNIFORM)), 64});
    FrameCustomPass pass;
    pass.encoder = std::make_shared<AnalysisCustomEncoder>();
    const FrameBufferBinding binding{0, 0, {{1, 0}, 16, 16}, 0, FrameAccessMode::READ, FrameBufferBindingKind::UNIFORM};
    pass.buffers.assign(MAX_FRAME_RESOURCE_DECLARATIONS / 2, binding);
    data.passes         = {pass, pass};
    const auto boundary = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(boundary));
    EXPECT_TRUE(std::get<FrameGraphAnalysis>(boundary).livePasses.empty());

    std::get<FrameCustomPass>(data.passes[1]).buffers.push_back(binding);
    std::get<FrameCustomPass>(data.passes[0]).buffers.front().range.buffer = {99, UINT32_MAX};
    const auto exceeded                                                    = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(exceeded));
    const auto &error = std::get<FrameError>(exceeded);
    EXPECT_EQ(error.code, FrameErrorCode::OUT_OF_MEMORY);
    EXPECT_NE(error.message.find("declaration budget"), std::string::npos);
    EXPECT_NE(error.message.find("pass=1"), std::string::npos);
}

TEST(FrameAnalysisBudget, MipLayerWorkIsChargedBeforeMergingIncludingDeadPasses)
{
    for (const bool live : {false, true}) {
        SCOPED_TRACE(live);
        FrameGraphData data;
        auto           image         = ColorTarget();
        image.descriptor.mipLevels   = 4;
        image.descriptor.arrayLayers = 16;
        image.descriptor.usage       = ImageUsageFlagBit::STORAGE;
        data.images.push_back(image);
        FrameCustomPass pass;
        pass.encoder    = std::make_shared<AnalysisCustomEncoder>();
        pass.sideEffect = live;
        FrameImageBinding binding;
        binding.image  = {1, 0};
        binding.kind   = FrameImageBindingKind::STORAGE;
        binding.access = FrameAccessMode::WRITE;
        binding.view   = {ImageViewType::VIEW_2D_ARRAY, 0, 4, 0, 16};
        pass.images.assign(MAX_FRAME_ACCESS_WORK / 64, binding);
        data.passes.push_back(pass);
        const auto boundary = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
        ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(boundary));
        const auto &analysis = std::get<FrameGraphAnalysis>(boundary);
        EXPECT_EQ(analysis.livePasses.size(), live ? 1u : 0u);
        ASSERT_EQ(analysis.passResourceUses.size(), 1u);
        EXPECT_EQ(analysis.passResourceUses[0].images.size(), live ? pass.images.size() : 0u);
        if (live) {
            const auto &use = analysis.passResourceUses[0].images.back();
            EXPECT_EQ(use.image, binding.image);
            EXPECT_EQ(use.range.levels, 4u);
            EXPECT_EQ(use.range.layers, 16u);
        }

        std::get<FrameCustomPass>(data.passes[0]).images.push_back(binding);
        const auto exceeded = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
        ASSERT_TRUE(std::holds_alternative<FrameError>(exceeded));
        const auto &error = std::get<FrameError>(exceeded);
        EXPECT_EQ(error.code, FrameErrorCode::OUT_OF_MEMORY);
        EXPECT_NE(error.message.find("access work budget"), std::string::npos);
        EXPECT_NE(error.message.find("pass=0"), std::string::npos);
        EXPECT_NE(error.message.find("image=0"), std::string::npos);
    }
}

TEST(FrameResourceUses, MergedContentRangesPreservePartialProducersAndCustomOrder)
{
    FrameGraphData data;
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_SRC)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    FrameGraphBuffer destination;
    destination.size      = 64;
    destination.transient = Buffer::Descriptor{64, BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_DST, MemoryType::GPU_ONLY};
    data.buffers.push_back(destination);
    data.passes.push_back(BufferCopyPass{{1, 0}, {1, 1}, 0, 0, 32});
    data.passes.push_back(BufferCopyPass{{1, 0}, {1, 1}, 32, 32, 32});
    FrameCustomPass pass;
    pass.encoder    = std::make_shared<AnalysisCustomEncoder>();
    pass.sideEffect = true;
    for (const uint64_t offset : {32u, 16u, 32u})
        pass.buffers.push_back({0, 0, {{1, 1}, offset, 16}, 0, FrameAccessMode::READ_WRITE, FrameBufferBindingKind::STORAGE});
    data.passes.push_back(pass);
    data.exports.push_back({{1, 1}, 0, 64});
    const auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(result));
    const auto &analysis = std::get<FrameGraphAnalysis>(result);
    EXPECT_EQ(analysis.livePasses, (std::vector<uint32_t>{0, 1, 2}));
    const auto &uses = analysis.passResourceUses[2].buffers;
    ASSERT_EQ(uses.size(), 3u);
    EXPECT_EQ(uses[0].range.offset, 32u);
    EXPECT_EQ(uses[1].range.offset, 16u);
    EXPECT_EQ(uses[2].range.offset, 32u);

    std::get<BufferCopyPass>(data.passes[0]).size = 16;
    const auto missing                            = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(missing));
    const auto &error = std::get<FrameError>(missing);
    EXPECT_NE(error.message.find("pass=2"), std::string::npos);
    EXPECT_NE(error.message.find("buffer=1"), std::string::npos);
    EXPECT_NE(error.message.find("range=[16,48)"), std::string::npos);
}

TEST(FrameResourceUses, DiscardWritesNeverBecomeDefinedContents)
{
    FrameGraphData data;
    data.images.push_back(ColorTarget());
    FrameRasterPass clear;
    clear.color = {1, 0};
    data.passes.push_back(clear);
    auto discard  = clear;
    discard.load  = LoadOp::LOAD;
    discard.store = StoreOp::DONT_CARE;
    data.passes.push_back(discard);
    data.imageExports.push_back({1, 0});
    const auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    const auto &error = std::get<FrameError>(result);
    EXPECT_NE(error.message.find("Export reads undefined contents"), std::string::npos);
    EXPECT_NE(error.message.find("image=0"), std::string::npos);
    EXPECT_NE(error.message.find("range=[0,64)"), std::string::npos);
}

TEST(FrameAnalysisDiagnostics, InvalidHandlesReportPassAndRangeWithoutDereferencingThem)
{
    FrameGraphData data;
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_SRC)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    data.buffers.push_back({BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_DST)), 64});
    data.passes.push_back(BufferCopyPass{{1, 0}, {1, 1}, 0, 0, 16});
    data.passes.push_back(BufferCopyPass{{42, UINT32_MAX}, {1, 1}, 8, 0, 16});
    const auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    const auto &error = std::get<FrameError>(result);
    EXPECT_EQ(error.code, FrameErrorCode::COMPILE_FAILED);
    for (const auto *part : {"pass=1", "buffer=4294967295", "graph=42", "offset=8", "size=16"})
        EXPECT_NE(error.message.find(part), std::string::npos) << error.message;
}

TEST(FrameAccessBoundaries, LastValuesAreValidButEndAndOutOfRangeAreRejected)
{
    FrameBufferBinding buffer;
    buffer.range  = {{1, 0}, 0, 16};
    buffer.kind   = FrameBufferBindingKind::STORAGE;
    buffer.access = FrameAccessMode::READ_WRITE;
    ASSERT_TRUE(std::holds_alternative<RasterBufferRange>(ResolveFrameBufferRange(buffer, 64)));
    for (const auto kind : {FrameBufferBindingKind::END, static_cast<FrameBufferBindingKind>(UINT8_MAX)}) {
        buffer.kind = kind;
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveFrameBufferRange(buffer, 64)));
    }
    buffer.kind = FrameBufferBindingKind::STORAGE;
    for (const auto access : {FrameAccessMode::END, static_cast<FrameAccessMode>(UINT8_MAX)}) {
        buffer.access = access;
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveFrameBufferRange(buffer, 64)));
    }
    FrameImageBinding image;
    image.kind            = FrameImageBindingKind::STORAGE;
    image.access          = FrameAccessMode::READ_WRITE;
    const auto descriptor = ColorTarget().descriptor;
    ASSERT_TRUE(std::holds_alternative<RasterImageView>(ResolveFrameImageView(image, descriptor, true)));
    for (const auto kind : {FrameImageBindingKind::END, static_cast<FrameImageBindingKind>(UINT8_MAX)}) {
        image.kind = kind;
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveFrameImageView(image, descriptor, true)));
    }
    image.kind = FrameImageBindingKind::STORAGE;
    for (const auto access : {FrameAccessMode::END, static_cast<FrameAccessMode>(UINT8_MAX)}) {
        image.access = access;
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveFrameImageView(image, descriptor, true)));
    }
}

TEST(FrameAnalysisDiagnostics, InvalidImageCopyReportsRequestedMipAndLayer)
{
    FrameGraphData data;
    data.images.push_back(ColorTarget());
    BufferImageCopyPass copy;
    copy.image                     = {1, 0};
    copy.region.subRange.level     = 7;
    copy.region.subRange.baseLayer = 9;
    data.passes.push_back(copy);
    const auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    const auto &error = std::get<FrameError>(result);
    EXPECT_EQ(error.code, FrameErrorCode::COMPILE_FAILED);
    for (const auto *part : {"pass=0", "image=0", "mip=7", "layer=9"})
        EXPECT_NE(error.message.find(part), std::string::npos) << error.message;
}

TEST(FrameImageContents, NormalizedSnapshotsPreserveHolesAndRejectInvalidDeclarations)
{
    FrameGraphImage image;
    image.descriptor.format    = PixelFormat::RGBA8_UNORM;
    image.descriptor.extent    = {4, 4, 1};
    image.descriptor.mipLevels = 2;
    image.initial              = ImageLayout::SHADER_READ_ONLY;
    const std::vector<ImageContentSpan> ranges{{0, 4}, {8, 12}, {16, 20}};
    image.initializedContents = std::make_shared<const std::vector<ImageContentSpan>>(ranges);
    const auto resolved       = ResolveInitializedImageContents(image);
    ASSERT_TRUE(std::holds_alternative<ResolvedImageContents>(resolved));
    EXPECT_EQ(std::get<ResolvedImageContents>(resolved).ranges, ranges);
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(image, 2)));
    for (const auto &invalid :
         std::vector<std::vector<ImageContentSpan>>{{{0, 0}}, {{0, 21}}, {{8, 12}, {0, 4}}, {{0, 4}, {4, 8}}, {{0, 8}, {4, 12}}}) {
        auto copy                = image;
        copy.initializedContents = std::make_shared<const std::vector<ImageContentSpan>>(invalid);
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(copy)));
    }
    for (uint32_t mode = 0; mode < 4; ++mode) {
        auto copy = image;
        switch (mode) {
        case 0: copy.initialized = true; break;
        case 1: copy.initializedRegions = {{0, 0, {{0, 0}, {4, 1}}}}; break;
        case 2: copy.transient = true; break;
        case 3: copy.initial = ImageLayout::UNDEFINED; break;
        }
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(copy)));
    }
    image.initial             = ImageLayout::UNDEFINED;
    image.initializedContents = std::make_shared<const std::vector<ImageContentSpan>>();
    EXPECT_TRUE(std::holds_alternative<ResolvedImageContents>(ResolveInitializedImageContents(image)));
}

TEST(FrameImageContents, FinalContentsFollowLiveWritesAndPreservePartialRows)
{
    FrameGraphData data;
    auto           color    = ColorTarget();
    color.descriptor.extent = {4, 4, 1};
    color.transient         = false;
    color.image             = ImagePtr(new Image());
    data.images.push_back(color);
    FrameRasterPass clear;
    clear.color = {1, 0};
    data.passes.push_back(clear);
    auto dead  = clear;
    dead.store = StoreOp::DONT_CARE;
    data.passes.push_back(dead);
    data.passes.push_back(clear);
    data.imageExports.push_back({1, 0});
    const auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(result));
    const auto &analysis = std::get<FrameGraphAnalysis>(result);
    EXPECT_EQ(analysis.livePasses, (std::vector<uint32_t>{2}));
    ASSERT_TRUE(analysis.finalImageContents.front());
    EXPECT_EQ(*analysis.finalImageContents.front(), (std::vector<ImageContentSpan>{{0, 16}}));

    FrameGraphImage imported;
    imported.descriptor = color.descriptor;
    imported.initial = imported.final = ImageLayout::SHADER_READ_ONLY;
    imported.initializedRegions       = {{0, 0, {{0, 0}, {2, 2}}}};
    const auto initial                = ResolveInitializedImageContents(imported);
    ASSERT_TRUE(std::holds_alternative<ResolvedImageContents>(initial));
    imported.initializedRegions.clear();
    imported.initializedContents = std::make_shared<const std::vector<ImageContentSpan>>(std::get<ResolvedImageContents>(initial).ranges);
    const auto replayed          = ResolveInitializedImageContents(imported);
    ASSERT_TRUE(std::holds_alternative<ResolvedImageContents>(replayed));
    EXPECT_EQ(std::get<ResolvedImageContents>(replayed).ranges, (std::vector<ImageContentSpan>{{0, 2}, {4, 6}}));
}

TEST(FrameGraphHardening, Bgra8CopyAndImportedDescriptorValidation)
{
    for (const auto format : {PixelFormat::BGRA8_UNORM, PixelFormat::BGRA8_SRGB}) {
        FrameGraphData data;
        data.buffers.push_back(
            {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_SRC)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
        FrameGraphImage image = ColorTarget();
        image.descriptor.format = format;
        image.descriptor.extent = {4, 4, 1};
        image.descriptor.usage  = ImageUsageFlagBit::TRANSFER_DST | ImageUsageFlagBit::RENDER_TARGET;
        data.images.push_back(image);
        BufferImageCopyPass copy;
        copy.buffer             = {1, 0};
        copy.image              = {1, 0};
        copy.direction          = ImageCopyDirection::BUFFER_TO_IMAGE;
        copy.region.imageExtent = {4, 4, 1};
        copy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
        data.passes.push_back(copy);
        data.imageExports.push_back({1, 0});
        EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    }

    // Imported D32 image with illegal STORAGE usage must be rejected before backend compilation.
    FrameGraphData illegal;
    FrameGraphImage depth;
    depth.transient         = false;
    depth.image             = ImagePtr(new Image());
    depth.descriptor.extent = {4, 4, 1};
    depth.descriptor.format = PixelFormat::D32;
    depth.descriptor.usage  = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::STORAGE;
    illegal.images.push_back(depth);
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, illegal))));

    // Imported buffer size mismatch (< and > actualSize) must be rejected with INVALID_ARGUMENT.
    for (const uint64_t declaredSize : {32ull, 128ull}) {
        FrameGraphData mismatch;
        mismatch.buffers.push_back(
            {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_SRC, 64)), declaredSize, CopyBufferState::COMMON, CopyBufferState::COMMON,
             true});
        const auto error = AnalyzeFrameGraph(FrozenFrameGraph(1, mismatch));
        ASSERT_TRUE(std::holds_alternative<FrameError>(error));
        EXPECT_EQ(std::get<FrameError>(error).code, FrameErrorCode::INVALID_ARGUMENT);
    }

    // Imported image descriptor mismatch against Image::GetDescriptor() must be rejected with INVALID_ARGUMENT.
    class DescribedImage final : public Image {
    public:
        explicit DescribedImage(Descriptor d) : desc(d)
        {
        }
        const Descriptor &GetDescriptor() const noexcept override
        {
            return desc;
        }

    private:
        Descriptor desc;
    };
    FrameGraphData imageMismatch;
    auto           actualDesc = ColorTarget().descriptor;
    FrameGraphImage importedImg;
    importedImg.transient  = false;
    importedImg.image      = ImagePtr(new DescribedImage(actualDesc));
    importedImg.descriptor = actualDesc;
    importedImg.descriptor.extent.width = 16;
    imageMismatch.images.push_back(importedImg);
    const auto imgError = AnalyzeFrameGraph(FrozenFrameGraph(1, imageMismatch));
    ASSERT_TRUE(std::holds_alternative<FrameError>(imgError));
    EXPECT_EQ(std::get<FrameError>(imgError).code, FrameErrorCode::INVALID_ARGUMENT);
}

TEST(FrameGraphHardening, IndirectComputePreservesUpstreamWritesAndRejectsStorageHazards)
{
    FrameGraphData data;
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::TRANSFER_SRC)), 64, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    FrameGraphBuffer output;
    output.size      = 64;
    output.transient = Buffer::Descriptor{64, BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_DST | BufferUsageFlagBit::INDIRECT,
                                          MemoryType::GPU_ONLY};
    data.buffers.push_back(output);
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::INDIRECT | BufferUsageFlagBit::STORAGE)), 64, CopyBufferState::COMMON,
         CopyBufferState::COMMON, true});
    data.passes.push_back(BufferCopyPass{{1, 0}, {1, 1}, 0, 0, 64});

    ShaderReflection reflection;
    reflection.threadGroupSize[0] = reflection.threadGroupSize[1] = reflection.threadGroupSize[2] = 1;
    ShaderResource readOnly{"inBuf", ShaderResourceType::STORAGE_BUFFER, 0, 0, 1};
    readOnly.stages        = ShaderStageFlagBit::CS;
    readOnly.access        = ShaderResourceAccess::READ_ONLY;
    readOnly.bufferKind    = ShaderBufferKind::RAW;
    ShaderResource writeOut{"outBuf", ShaderResourceType::STORAGE_BUFFER, 0, 1, 1};
    writeOut.stages        = ShaderStageFlagBit::CS;
    writeOut.access        = ShaderResourceAccess::READ_WRITE;
    writeOut.bufferKind    = ShaderBufferKind::RAW;
    reflection.resources   = {readOnly, writeOut};

    FrameComputePass compute;
    compute.shader   = ShaderPtr(new AnalysisShader(reflection));
    compute.dispatch = ComputeIndirectDispatch{{{1, 2}, 0, 16}};
    ComputeBindingDraft draft;
    // Same buffer serves both INDIRECT and READ_ONLY STORAGE in one pass.
    draft.buffers.push_back({0, 0, {{1, 2}, 16, 16}, 0, FrameAccessMode::READ, FrameBufferBindingKind::STORAGE, ShaderResourceAccess::READ_ONLY,
                             ShaderBufferKind::RAW, 0});
    draft.buffers.push_back({0, 1, {{1, 1}, 0, 64}, 0, FrameAccessMode::WRITE, FrameBufferBindingKind::STORAGE, ShaderResourceAccess::READ_WRITE,
                             ShaderBufferKind::RAW, 0});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(compute, std::move(draft))));
    data.passes.push_back(compute);
    data.exports.push_back({{1, 1}, 0, 64});

    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    // Pass 0 (upstream copy/clear) MUST remain live because indirect dispatch can execute zero groups.
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analyzed).livePasses, (std::vector<uint32_t>{0, 1}));

    // By contrast, a direct CmdDispatch writing the full range may cull the overwritten upstream copy.
    auto directOverwrite = data;
    std::get<FrameComputePass>(directOverwrite.passes[1]).dispatch = CmdDispatch{1, 1, 1};
    const auto directAnalyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, directOverwrite));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(directAnalyzed));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(directAnalyzed).livePasses, (std::vector<uint32_t>{1}));

    // Overlapping writable storage buffer ranges in one Compute pass must be rejected.
    ShaderReflection hazardRefl = reflection;
    hazardRefl.resources[0].access = ShaderResourceAccess::READ_WRITE;
    FrameComputePass hazard;
    hazard.shader   = ShaderPtr(new AnalysisShader(hazardRefl));
    hazard.dispatch = CmdDispatch{1, 1, 1};
    ComputeBindingDraft hazardDraft;
    hazardDraft.buffers.push_back({0, 0, {{1, 1}, 0, 32}, 0, FrameAccessMode::READ, FrameBufferBindingKind::STORAGE, ShaderResourceAccess::READ_WRITE,
                                   ShaderBufferKind::RAW, 0});
    hazardDraft.buffers.push_back({0, 1, {{1, 1}, 16, 32}, 0, FrameAccessMode::WRITE, FrameBufferBindingKind::STORAGE,
                                   ShaderResourceAccess::READ_WRITE, ShaderBufferKind::RAW, 0});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(hazard, std::move(hazardDraft))));
    data.passes[1] = hazard;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}

TEST(FrameFormatFeatures, MixedNearestAndLinearSamplersInSameStageDoNotFalseRejectFloat32)
{
    FrameGraphData data;
    data.images.push_back(ColorTarget());
    auto scalarImg              = ColorTarget();
    scalarImg.descriptor.format = PixelFormat::R32_SFLOAT;
    scalarImg.descriptor.usage |= ImageUsageFlagBit::SAMPLED;
    data.images.push_back(scalarImg);
    FrameRasterPass init;
    init.color = {1, 1};
    data.passes.push_back(init);

    ShaderReflection reflection;
    ShaderResource   tex;
    tex.name    = "DepthR32";
    tex.binding = 0;
    tex.type    = ShaderResourceType::SAMPLED_IMAGE;
    tex.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 1u};
    tex.stages  = ShaderStageFlagBit::FS;
    ShaderResource linearSmp;
    linearSmp.name    = "LinearSmp";
    linearSmp.binding = 1;
    linearSmp.type    = ShaderResourceType::SAMPLER;
    linearSmp.sampler = ShaderSamplerType::REGULAR;
    linearSmp.stages  = ShaderStageFlagBit::FS;
    ShaderResource nearestSmp = linearSmp;
    nearestSmp.name           = "NearestSmp";
    nearestSmp.binding        = 2;
    reflection.resources      = {tex, linearSmp, nearestSmp};

    Sampler::Descriptor linearDesc{};
    linearDesc.minFilter = linearDesc.magFilter = Filter::LINEAR;
    Sampler::Descriptor nearestDesc{};
    nearestDesc.minFilter = nearestDesc.magFilter = Filter::NEAREST;
    nearestDesc.mipmapMode                        = MipFilter::NEAREST;

    FrameRasterPass pass;
    pass.color      = {1, 0};
    pass.sideEffect = true;
    RasterDraw draw;
    draw.shader  = ShaderPtr(new AnalysisShader(reflection));
    draw.command = {3, 1, 0, 0};
    RasterBindingDraft draft;
    draft.images.push_back({0, 0, {1, 1}, {}});
    draft.samplers.push_back({0, 1, SamplerPtr(new AnalysisSampler(linearDesc))});
    draft.samplers.push_back({0, 2, SamplerPtr(new AnalysisSampler(nearestDesc))});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
    pass.draws.push_back(std::move(draw));
    data.passes.push_back(std::move(pass));

    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    const auto noFilter = [](PixelFormat) { return PixelFormatFeatureFlagBit::COLOR | PixelFormatFeatureFlagBit::SAMPLE; };
    EXPECT_FALSE(ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), noFilter));
}

TEST(FrameGraphExpressiveness, MrtValidationSubresourceAliasingAndBlendStates)
{
    const auto makeImage = [](PixelFormat fmt, Extent3D ext = {8, 8, 1}, SampleCount samples = SampleCount::X1) {
        auto img               = ColorTarget();
        img.descriptor.format  = fmt;
        img.descriptor.extent  = ext;
        img.descriptor.samples = samples;
        img.descriptor.usage   = samples == SampleCount::X1 ? (ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED)
                                                            : ImageUsageFlags(ImageUsageFlagBit::RENDER_TARGET);
        return img;
    };

    // Valid 4-RT mixed formats with per-RT independent blend states.
    FrameGraphData valid;
    valid.images.push_back(makeImage(PixelFormat::RGBA16_SFLOAT));
    valid.images.push_back(makeImage(PixelFormat::R32_SFLOAT));
    valid.images.push_back(makeImage(PixelFormat::RG16_SFLOAT));
    valid.images.push_back(makeImage(PixelFormat::R8_UNORM));
    FrameRasterPass mrt;
    mrt.colors = {
        RasterColorAttachment{.image = {1, 0}, .load = LoadOp::CLEAR, .store = StoreOp::STORE, .clear = {0.1f, 0.2f, 0.3f, 1.f}},
        RasterColorAttachment{.image = {1, 1}, .load = LoadOp::CLEAR, .store = StoreOp::STORE, .clear = {0.5f, 0.f, 0.f, 0.f}},
        RasterColorAttachment{.image = {1, 2}, .load = LoadOp::CLEAR, .store = StoreOp::STORE, .clear = {0.25f, 0.75f, 0.f, 0.f}},
        RasterColorAttachment{.image = {1, 3}, .load = LoadOp::CLEAR, .store = StoreOp::STORE, .clear = {0.5f, 0.f, 0.f, 0.f}},
    };
    mrt.sideEffect = true;
    RasterDraw draw;
    draw.shader      = ShaderPtr(new AnalysisShader({}));
    draw.command     = {3, 1, 0, 0};
    draw.blendStates = {BlendState{.blendEn = true}, BlendState{.blendEn = false}, BlendState{.blendEn = false, .writeMask = 0x3},
                        BlendState{.blendEn = false, .writeMask = 0x1}};
    mrt.draws.push_back(draw);
    valid.passes.push_back(mrt);
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, valid));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    // Verify ValidateFrameFormatFeatures checks BLEND across MRT attachments.
    const auto noBlendForRt0 = [](PixelFormat fmt) {
        return fmt == PixelFormat::RGBA16_SFLOAT ? PixelFormatFeatureFlags(PixelFormatFeatureFlagBit::COLOR)
                                                 : PixelFormatFeatureFlags(PixelFormatFeatureFlagBit::COLOR | PixelFormatFeatureFlagBit::BLEND);
    };
    EXPECT_TRUE(ValidateFrameFormatFeatures(valid, std::get<FrameGraphAnalysis>(analyzed), noBlendForRt0).has_value());

    // Reject mixing legacy color with colors.
    {
        auto bad                                    = valid;
        std::get<FrameRasterPass>(bad.passes[0]).color = {1, 0};
        const auto err                              = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // Reject >8 color attachments.
    {
        auto bad = valid;
        while (bad.images.size() < 9)
            bad.images.push_back(makeImage(PixelFormat::RGBA8_UNORM));
        auto &pass = std::get<FrameRasterPass>(bad.passes[0]);
        pass.colors.clear();
        for (uint32_t i = 0; i < 9; ++i)
            pass.colors.push_back(RasterColorAttachment{.image = {1, i}});
        pass.draws[0].blendStates.clear();
        const auto err = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // Reject subresource aliasing across two MRT slots.
    {
        auto bad                                                = valid;
        std::get<FrameRasterPass>(bad.passes[0]).colors[2].image = {1, 0};
        const auto err                                          = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // Reject extent mismatch across MRT attachments.
    {
        auto bad                        = valid;
        bad.images[1].descriptor.extent = {4, 4, 1};
        const auto err                  = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // Reject sample count mismatch across MRT attachments (valid 4x MSAA RGBA8 vs 1x RT0).
    {
        auto bad       = valid;
        bad.images[1]  = makeImage(PixelFormat::RGBA8_UNORM, {8, 8, 1}, SampleCount::X4);
        const auto err = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // Reject mismatched blendStates count.
    {
        auto bad = valid;
        std::get<FrameRasterPass>(bad.passes[0]).draws[0].blendStates.pop_back();
        const auto err = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
}

TEST(FrameGraphExpressiveness, ReadOnlyDepthAllowsSimultaneousSamplingAndRejectsWrites)
{
    FrameGraphData data;
    data.images.push_back(ColorTarget());
    auto depth              = ColorTarget();
    depth.descriptor.format = PixelFormat::D32;
    depth.descriptor.extent = {8, 8, 1};
    depth.descriptor.usage  = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
    data.images.push_back(depth);

    // Initialize depth via ClearImagePass.
    ClearImagePass clearDepth;
    clearDepth.image = {1, 1};
    clearDepth.depth = 0.5f;
    data.passes.push_back(clearDepth);

    ShaderReflection refl;
    ShaderResource   depthTex{"DepthTex", ShaderResourceType::SAMPLED_IMAGE, 0, 0, 1};
    depthTex.stages  = ShaderStageFlagBit::FS;
    depthTex.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 1u};
    refl.resources   = {depthTex};

    FrameRasterPass readPass;
    readPass.color      = {1, 0};
    readPass.depth      = RasterDepthAttachment{.image = {1, 1}, .load = LoadOp::LOAD, .store = StoreOp::STORE, .readOnly = true};
    readPass.sideEffect = true;
    RasterDraw draw;
    draw.shader  = ShaderPtr(new AnalysisShader(refl));
    draw.command = {3, 1, 0, 0};
    draw.depth   = {.test = true, .write = false, .compare = CompareOp::LESS_OR_EQUAL};
    RasterBindingDraft draft;
    draft.images.push_back({0, 0, {1, 1}, {}});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
    readPass.draws.push_back(std::move(draw));
    data.passes.push_back(readPass);

    // Simultaneous read-only depth attachment + sampled image must succeed.
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analyzed).livePasses, (std::vector<uint32_t>{0, 1}));

    // Same co-sampling with readOnly=false must be rejected as an attachment hazard.
    {
        auto hazard                                           = data;
        std::get<FrameRasterPass>(hazard.passes[1]).depth->readOnly = false;
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, hazard))));
    }
    // readOnly=true with draw.depth.write=true must be rejected.
    {
        auto bad                                                      = data;
        std::get<FrameRasterPass>(bad.passes[1]).draws[0].depth.write = true;
        const auto err                                                = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // readOnly=true with LoadOp::CLEAR must be rejected.
    {
        auto bad                                             = data;
        std::get<FrameRasterPass>(bad.passes[1]).depth->load = LoadOp::CLEAR;
        const auto err                                       = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    // readOnly=true with StoreOp::DONT_CARE must be rejected.
    {
        auto bad                                              = data;
        std::get<FrameRasterPass>(bad.passes[1]).depth->store = StoreOp::DONT_CARE;
        const auto err                                        = AnalyzeFrameGraph(FrozenFrameGraph(1, bad));
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::INVALID_ARGUMENT);
    }
}

TEST(FrameGraphExpressiveness, ClearImagePassCullingAndExpandedFormats)
{
    FrameGraphData data;
    auto           unused = ColorTarget();
    data.images.push_back(unused);
    auto rg16              = ColorTarget();
    rg16.descriptor.format = PixelFormat::RG16_SFLOAT;
    rg16.descriptor.extent = {8, 8, 1};
    rg16.descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
    data.images.push_back(rg16);
    FrameGraphImage rg32 = rg16;
    rg32.descriptor.format = PixelFormat::RG32_SFLOAT;
    data.images.push_back(rg32);
    data.images.push_back(ColorTarget());

    // Dead clear (not read/exported) should be culled; live clears kept.
    data.passes.push_back(ClearImagePass{.image = {1, 0}, .color = {1.f, 0.f, 0.f, 1.f}});
    data.passes.push_back(ClearImagePass{.image = {1, 1}, .color = {0.25f, 0.75f, 0.f, 1.f}});
    data.passes.push_back(ClearImagePass{.image = {1, 2}, .color = {0.5f, 0.5f, 0.f, 1.f}});

    ShaderReflection refl;
    ShaderResource   rgTex{"RgTex", ShaderResourceType::SAMPLED_IMAGE, 0, 0, 1};
    rgTex.stages  = ShaderStageFlagBit::FS;
    rgTex.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 2u};
    ShaderResource rg32Tex = rgTex;
    rg32Tex.name           = "Rg32Tex";
    rg32Tex.binding        = 1;
    ShaderResource smp{"LinearSmp", ShaderResourceType::SAMPLER, 0, 2, 1};
    smp.stages  = ShaderStageFlagBit::FS;
    smp.sampler = ShaderSamplerType::REGULAR;
    refl.resources = {rgTex, rg32Tex, smp};

    FrameRasterPass samplePass;
    samplePass.color      = {1, 3};
    samplePass.sideEffect = true;
    RasterDraw draw;
    draw.shader  = ShaderPtr(new AnalysisShader(refl));
    draw.command = {3, 1, 0, 0};
    Sampler::Descriptor linearDesc{};
    linearDesc.minFilter = linearDesc.magFilter = Filter::LINEAR;
    RasterBindingDraft draft;
    draft.images.push_back({0, 0, {1, 1}, {}});
    draft.images.push_back({0, 1, {1, 2}, {}});
    draft.samplers.push_back({0, 2, SamplerPtr(new AnalysisSampler(linearDesc))});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(draft))));
    samplePass.draws.push_back(std::move(draw));
    data.passes.push_back(std::move(samplePass));

    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    // Pass 0 (unconsumed ClearImagePass) is culled; passes 1, 2, 3 remain live.
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analyzed).livePasses, (std::vector<uint32_t>{1, 2, 3}));
    // RG32_SFLOAT linear sampling requires FILTER feature.
    const auto noFilter = [](PixelFormat) { return PixelFormatFeatureFlagBit::COLOR | PixelFormatFeatureFlagBit::SAMPLE; };
    EXPECT_TRUE(ValidateFrameFormatFeatures(data, std::get<FrameGraphAnalysis>(analyzed), noFilter).has_value());
    // RG32_SFLOAT MSAA must be rejected.
    auto msaaRg32                         = data;
    msaaRg32.images[2].descriptor.samples = SampleCount::X4;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, msaaRg32))));
}

TEST(FrameResourceUses, StaticUniformReadsDoNotExhaustDynamicBindingValidationCache)
{
    FrameGraphData data;
    constexpr uint64_t dynBufferSize = 64u * 300u;
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::UNIFORM, 64u)), 64u, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    data.buffers.push_back(
        {BufferPtr(new AnalysisBuffer(BufferUsageFlagBit::UNIFORM, dynBufferSize)), dynBufferSize, CopyBufferState::COMMON, CopyBufferState::COMMON, true});
    data.images.push_back(ColorTarget());

    ShaderReflection refl;
    ShaderResource   staticUbo{"StaticUbo", ShaderResourceType::UNIFORM_BUFFER, 0, 0, 1};
    staticUbo.stages           = ShaderStageFlagBit::VS | ShaderStageFlagBit::FS;
    staticUbo.declarationOwner = "rhi-test/static-dyn-cache";
    ShaderResource dynUbo{"DynUbo", ShaderResourceType::UNIFORM_BUFFER_DYNAMIC, 1, 0, 1};
    dynUbo.stages           = ShaderStageFlagBit::VS | ShaderStageFlagBit::FS;
    dynUbo.declarationOwner = "rhi-test/static-dyn-cache";
    refl.resources          = {staticUbo, dynUbo};
    refl.declarations       = refl.resources;
    ShaderBlockMember member;
    member.name       = "value";
    member.size       = 16;
    member.alignment  = 16;
    member.scalarType = ShaderScalarType::FLOAT;
    member.kind       = ShaderTypeKind::VECTOR;
    member.cols       = 4;
    refl.blocks       = {{"StaticUbo", "StaticData", 0, 0, 64, {member}, 16}, {"DynUbo", "DynData", 1, 0, 64, {member}, 16}};
    refl.declaredBlocks = refl.blocks;
    const ShaderPtr shader(new AnalysisShader(std::move(refl)));

    // Build shared FrameBindingGroups so draws reuse identical group pointers while carrying static + dynamic bufferUses.
    RasterDraw templateDraw;
    templateDraw.shader  = shader;
    templateDraw.command = {3, 1, 0, 0};
    {
        RasterBindingDraft draft;
        draft.uniforms.push_back({0, 0, {{1, 0}, 0, 64}, 0});
        draft.uniforms.push_back({1, 0, {{1, 1}, 0, 64}, 0});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(templateDraw, std::move(draft))));
        templateDraw.groups[0].bufferUses.push_back({.binding = 0, .dynamicOffset = 0, .access = FrameAccessMode::READ});
    }

    FrameRasterPass pass;
    pass.color      = {1, 0};
    pass.load       = LoadOp::CLEAR;
    pass.sideEffect = true;
    pass.draws.reserve(270);
    for (uint32_t i = 0; i < 270; ++i) {
        RasterDraw draw = templateDraw;
        draw.groups[1].bufferUses = {{.binding = 0, .dynamicOffset = i * 64u, .access = FrameAccessMode::READ}};
        pass.draws.push_back(std::move(draw));
    }
    data.passes.push_back(std::move(pass));
    data.imageExports.push_back({1, 0});

    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    if (const auto *error = std::get_if<FrameError>(&analyzed))
        ADD_FAILURE() << error->message;
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));

    // Out-of-bounds dynamic offset on draw #269 must still be caught after >256 preceding draws.
    std::get<FrameRasterPass>(data.passes[0]).draws.back().groups[1].bufferUses = {
        {.binding = 0, .dynamicOffset = static_cast<uint32_t>(dynBufferSize), .access = FrameAccessMode::READ}};
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}
