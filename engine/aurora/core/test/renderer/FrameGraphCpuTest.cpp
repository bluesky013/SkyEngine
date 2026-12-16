#include "graph/FrameGraphBuilder.h"
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/rdg/FrameBindingLookup.h>
#include <aurora/rdg/FrameBindings.h>
#include <common/FrameObjectCache.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace sky;
using namespace sky::aurora;

namespace {
    class ContentBuffer final : public Buffer {
    public:
        uint64_t GetSize() const override
        {
            return 64;
        }
    };
    class AnalysisComputeShader final : public Shader {
    public:
        ShaderReflection        reflection;
        const ShaderReflection &GetReflection() const override
        {
            return reflection;
        }
    };
    class AnalysisCustomEncoder final : public FrameCustomPassEncoder {
    public:
        FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
        {
            return FrameOperationComplete{};
        }
    };
    ShaderPtr AnalysisShader(ShaderResourceType type, uint32_t binding = 0)
    {
        auto          *shader = new AnalysisComputeShader();
        ShaderResource resource;
        resource.type    = type;
        resource.binding = binding;
        resource.access = (type == ShaderResourceType::STORAGE_IMAGE || type == ShaderResourceType::STORAGE_BUFFER) ? ShaderResourceAccess::READ_WRITE
                                                                                                                    : ShaderResourceAccess::READ_ONLY;
        if (type == ShaderResourceType::STORAGE_BUFFER) {
            resource.bufferKind    = ShaderBufferKind::STRUCTURED;
            resource.elementStride = 16;
        }
        resource.texture.dimension = ShaderTextureDimension::D2;
        shader->reflection.resources.push_back(resource);
        return ShaderPtr(shader);
    }
    FrameGraphData ComputeBufferData()
    {
        FrameGraphData   data;
        FrameGraphBuffer buffer;
        buffer.buffer = BufferPtr(new ContentBuffer());
        buffer.size   = 64;
        buffer.initializedRanges.push_back({16, 16});
        data.buffers.push_back(std::move(buffer));
        FrameComputePass    pass;
        ComputeBindingDraft passBindings;
        pass.shader = AnalysisShader(ShaderResourceType::UNIFORM_BUFFER_DYNAMIC);
        passBindings.buffers.push_back({0, 0, {{1, 0}, 0, 16}, 16, FrameAccessMode::READ});
        pass.sideEffect = true;
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, passBindings)));
        data.passes.emplace_back(std::move(pass));
        return data;
    }
} // namespace

TEST(FrameComputeAnalysis, DynamicOffsetsDriveBoundsContentsAndProducerLiveness)
{
    auto data = ComputeBufferData();
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    data.buffers[0].initializedRanges = {{0, 16}};
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    data.buffers[0].initializedRanges.clear();
    data.buffers[0].initialized                                     = true;
    std::get<FrameComputePass>(data.passes[0]).groups[0].bufferUses = {{0, 64}};
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    auto &changed                           = std::get<FrameComputePass>(data.passes[0]);
    auto  changedBindings                   = ResolveComputeBindings(changed);
    changedBindings.buffers[0].range.offset = UINT64_MAX - 7;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(changed, std::move(changedBindings))));
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));

    data = ComputeBufferData();
    data.buffers[0].initializedRanges.clear();
    FrameGraphBuffer source;
    source.buffer      = BufferPtr(new ContentBuffer());
    source.size        = 64;
    source.initialized = true;
    data.buffers.push_back(std::move(source));
    data.passes.insert(data.passes.begin(), BufferCopyPass{{1, 1}, {1, 0}, 0, 16, 16});
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, std::move(data)));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analyzed).livePasses, (std::vector<uint32_t>{0, 1}));
}

TEST(FrameComputeAnalysis, ShaderBoundariesAndInvalidAccessAreValidated)
{
    for (const auto state : {CopyBufferState::SHADER_READ, CopyBufferState::UNORDERED_ACCESS}) {
        FrameGraphBuilder builder;
        auto              imported = builder.Import(BufferPtr(new ContentBuffer()), state, state, true);
        ASSERT_TRUE(std::holds_alternative<GraphBufferHandle>(imported));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export({std::get<GraphBufferHandle>(imported), 0, 16})));
        const auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
        EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(*graph)));
    }
    auto  data                   = ComputeBufferData();
    auto &compute                = std::get<FrameComputePass>(data.passes[0]);
    compute.groups[0].bufferUses = {{0, 16, static_cast<FrameAccessMode>(255)}};
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    FrameCustomPass custom;
    custom.encoder    = std::make_shared<AnalysisCustomEncoder>();
    custom.buffers    = ResolveComputeBindings(compute).buffers;
    custom.sideEffect = true;
    data.passes[0]    = custom;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}

TEST(FrameComputeAnalysis, DeclarationErrorsPrecedeCullingButDeadReadsDoNotRequireContents)
{
    auto data = ComputeBufferData();
    data.buffers[0].initializedRanges.clear();
    auto &pass      = std::get<FrameComputePass>(data.passes[0]);
    pass.sideEffect = false;
    const auto dead = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(dead));
    EXPECT_TRUE(std::get<FrameGraphAnalysis>(dead).livePasses.empty());
    EXPECT_TRUE(std::get<FrameGraphAnalysis>(dead).usedBuffers.empty());

    pass.dispatch          = CmdDispatch{0, 1, 1};
    const auto invalidPass = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(invalidPass));
    EXPECT_EQ(std::get<FrameError>(invalidPass).code, FrameErrorCode::INVALID_ARGUMENT);
    data.buffers[0].size       = 0;
    const auto invalidResource = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(invalidResource));
    EXPECT_EQ(std::get<FrameError>(invalidResource).code, FrameErrorCode::COMPILE_FAILED);

    data.buffers[0].size = 64;
    pass.dispatch        = CmdDispatch{1, 1, 1};
    pass.sideEffect      = true;
    const auto live      = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(live));
    EXPECT_EQ(std::get<FrameError>(live).code, FrameErrorCode::COMPILE_FAILED);
}

TEST(FrameComputeAnalysis, SparseBindingLookupKeepsDeclarationOrderAndDynamicOffsetOrder)
{
    auto               *shader = new AnalysisComputeShader();
    FrameComputePass    pass;
    ComputeBindingDraft passBindings;
    pass.shader = ShaderPtr(shader);
    ShaderResource storage;
    storage.type                 = ShaderResourceType::STORAGE_BUFFER_DYNAMIC;
    storage.set                  = 2;
    storage.binding              = 9;
    ShaderResource uniform       = storage;
    uniform.type                 = ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
    uniform.binding              = 1;
    shader->reflection.resources = {storage, uniform};
    passBindings.buffers = {{.set = 2, .binding = 9, .range = {.buffer = {.graph = 1, .index = 0}, .offset = 0, .size = 16}, .dynamicOffset = 48},
                            {.set = 2, .binding = 1, .range = {.buffer = {.graph = 1, .index = 0}, .offset = 0, .size = 16}, .dynamicOffset = 16}};
    const FrameBindingLookup<ShaderResource> resources(shader->reflection.resources);
    EXPECT_FALSE(resources.HasSet(0));
    EXPECT_FALSE(resources.HasSet(1));
    EXPECT_TRUE(resources.HasSet(2));
    EXPECT_EQ(resources.Find(2, 1), &shader->reflection.resources[1]);
    EXPECT_EQ(resources.Find(2, 8), nullptr);
    EXPECT_EQ(resources.Find(UINT32_MAX, UINT32_MAX), nullptr);
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, passBindings)));
    EXPECT_EQ(ResolveComputeDynamicOffsets(pass, 2), (std::vector<uint32_t>{16, 48}));
    EXPECT_EQ(passBindings.buffers[0].binding, 9u);
    EXPECT_EQ(passBindings.buffers[1].binding, 1u);

    const std::vector<ShaderResource>        duplicate{storage, storage};
    const FrameBindingLookup<ShaderResource> duplicates(duplicate);
    EXPECT_EQ(duplicates.Find(2, 9), &duplicate.front());
    shader->reflection.resources = duplicate;
    auto data                    = ComputeBufferData();
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, passBindings)));
    data.passes[0] = std::move(pass);
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, std::move(data)))));
}

TEST(FrameComputeAnalysis, ViewNormalizationPreservesDescriptorAndCustomPolicies)
{
    Image::Descriptor desc;
    desc.format      = PixelFormat::RGBA8_UNORM;
    desc.extent      = {.width = 8, .height = 8, .depth = 1};
    desc.mipLevels   = 3;
    desc.arrayLayers = 2;
    desc.usage       = ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::STORAGE;
    FrameImageBinding binding;
    binding.kind       = FrameImageBindingKind::STORAGE;
    binding.view       = {.type = ImageViewType::VIEW_2D_ARRAY, .baseMip = 1, .mipCount = 0, .baseLayer = 1, .layerCount = 1};
    const auto custom  = ResolveFrameImageView(binding, desc);
    const auto sampled = ResolveRasterImageView(binding.view, desc);
    ASSERT_TRUE(std::holds_alternative<RasterImageView>(custom));
    ASSERT_TRUE(std::holds_alternative<RasterImageView>(sampled));
    EXPECT_EQ(std::get<RasterImageView>(custom), std::get<RasterImageView>(sampled));
    EXPECT_EQ(std::get<RasterImageView>(custom).mipCount, 2u);
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveFrameImageView(binding, desc, true)));
    binding.view.mipCount = 1;
    EXPECT_TRUE(std::holds_alternative<RasterImageView>(ResolveFrameImageView(binding, desc, true)));
    desc.usage = ImageUsageFlagBit::STORAGE;
    EXPECT_TRUE(std::holds_alternative<RasterImageView>(ResolveFrameImageView(binding, desc, true)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveRasterImageView(binding.view, desc)));
}

TEST(FrameComputeAnalysis, StorageImageWritesDefineOnlyTheirSelectedMip)
{
    FrameGraphData  data;
    FrameGraphImage image;
    image.image                = ImagePtr(new Image());
    image.descriptor.extent    = {4, 4, 1};
    image.descriptor.format    = PixelFormat::RGBA8_UNORM;
    image.descriptor.usage     = ImageUsageFlagBit::STORAGE;
    image.descriptor.mipLevels = 2;
    data.images.push_back(std::move(image));
    FrameComputePass    pass;
    ComputeBindingDraft passBindings;
    pass.shader = AnalysisShader(ShaderResourceType::STORAGE_IMAGE);
    passBindings.images.push_back({0, 0, {1, 0}, {}, FrameAccessMode::WRITE});
    pass.sideEffect = true;
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, passBindings)));
    data.passes.emplace_back(pass);
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    passBindings.images[0].view.mipCount = 1;
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, passBindings)));
    data.passes[0] = pass;
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    data.imageExports.push_back({1, 0});
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    passBindings.images[0].view.baseMip = 1;
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, passBindings)));
    data.passes.emplace_back(pass);
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    passBindings.images[0].access = FrameAccessMode::READ_WRITE;
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, passBindings)));
    data.passes.emplace_back(pass);
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}

TEST(FrameComputeAnalysis, CustomStorageReadsRequireContentsAndPreserveTheirProducer)
{
    FrameGraphData  data;
    FrameGraphImage image;
    image.image             = ImagePtr(new Image());
    image.descriptor.extent = {4, 4, 1};
    image.descriptor.format = PixelFormat::RGBA8_UNORM;
    image.descriptor.usage  = ImageUsageFlagBit::STORAGE;
    data.images.push_back(std::move(image));
    FrameCustomPass read;
    read.encoder = std::make_shared<AnalysisCustomEncoder>();
    read.images.push_back({0, 0, {1, 0}, {}, FrameAccessMode::READ, FrameImageBindingKind::STORAGE});
    read.sideEffect = true;
    data.passes.emplace_back(read);
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    FrameComputePass    write;
    ComputeBindingDraft writeBindings;
    write.shader = AnalysisShader(ShaderResourceType::STORAGE_IMAGE);
    writeBindings.images.push_back({0, 0, {1, 0}, {}, FrameAccessMode::WRITE});
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(write, writeBindings)));
    data.passes.insert(data.passes.begin(), write);
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analyzed).livePasses, (std::vector<uint32_t>{0, 1}));
    for (const auto kind : {FrameImageBindingKind::REFLECTED, FrameImageBindingKind::SAMPLED, static_cast<FrameImageBindingKind>(255)}) {
        read.images[0].kind = kind;
        data.passes[1]      = read;
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    }
    read.images[0].kind   = FrameImageBindingKind::SAMPLED;
    read.images[0].access = FrameAccessMode::WRITE;
    data.images[0].descriptor.usage |= ImageUsageFlagBit::SAMPLED;
    data.passes[1] = read;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    data.passes.pop_back();
    auto &changed                  = std::get<FrameComputePass>(data.passes[0]);
    auto  changedBindings          = ResolveComputeBindings(changed);
    changedBindings.images[0].kind = FrameImageBindingKind::SAMPLED;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(changed, std::move(changedBindings))));
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}

TEST(FrameComputeAnalysis, CustomStorageImagesRequireSingleSampleButAllowMultipleMips)
{
    for (bool transient : {false, true}) {
        SCOPED_TRACE(transient);
        for (const auto access : {FrameAccessMode::READ, FrameAccessMode::WRITE, FrameAccessMode::READ_WRITE}) {
            SCOPED_TRACE(static_cast<uint32_t>(access));
            FrameGraphData  data;
            FrameGraphImage image;
            if (!transient)
                image.image = ImagePtr(new Image());
            image.transient            = transient;
            image.final                = ImageLayout::GENERAL;
            image.descriptor.extent    = {4, 4, 1};
            image.descriptor.format    = PixelFormat::RGBA8_UNORM;
            image.descriptor.usage     = ImageUsageFlagBit::STORAGE;
            image.descriptor.memory    = MemoryType::GPU_ONLY;
            image.descriptor.mipLevels = 2;
            data.images.push_back(image);
            FrameCustomPass pass;
            pass.encoder = std::make_shared<AnalysisCustomEncoder>();
            pass.images.push_back({0, 0, {1, 0}, {}, FrameAccessMode::WRITE, FrameImageBindingKind::STORAGE});
            data.passes.emplace_back(pass);
            pass.images[0].access = access;
            pass.sideEffect       = true;
            data.passes.emplace_back(pass);
            ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));

            auto &desc     = data.images[0].descriptor;
            desc.mipLevels = 1;
            for (const auto samples : {SampleCount::X2, SampleCount::X4, SampleCount::X8}) {
                SCOPED_TRACE(static_cast<uint32_t>(samples));
                desc.samples = samples;
                for (bool renderTarget : {false, true}) {
                    SCOPED_TRACE(renderTarget);
                    desc.usage = ImageUsageFlagBit::STORAGE;
                    if (renderTarget)
                        desc.usage |= ImageUsageFlagBit::RENDER_TARGET;
                    const auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
                    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
                    EXPECT_EQ(std::get<FrameError>(result).code, FrameErrorCode::UNSUPPORTED);
                }
            }
        }
    }
}

TEST(FrameComputeAnalysis, ZeroDispatchDimensionsAreInvalid)
{
    for (uint32_t axis = 0; axis < 3; ++axis) {
        auto      data         = ComputeBufferData();
        auto     &pass         = std::get<FrameComputePass>(data.passes[0]);
        auto     &direct       = std::get<CmdDispatch>(pass.dispatch);
        uint32_t *dimensions[] = {&direct.x, &direct.y, &direct.z};
        *dimensions[axis]      = 0;
        const auto result      = AnalyzeFrameGraph(FrozenFrameGraph(1, std::move(data)));
        ASSERT_TRUE(std::holds_alternative<FrameError>(result));
        EXPECT_EQ(std::get<FrameError>(result).code, FrameErrorCode::INVALID_ARGUMENT);
    }
}

TEST(FrameComputeAnalysis, CustomBufferKindsAndReadContentsAreIndependent)
{
    auto data = ComputeBufferData();
    data.buffers[0].initializedRanges.clear();
    FrameCustomPass read;
    read.encoder    = std::make_shared<AnalysisCustomEncoder>();
    read.sideEffect = true;
    read.buffers.push_back({0, 0, {{1, 0}, 16, 16}, 0, FrameAccessMode::READ, FrameBufferBindingKind::STORAGE});
    data.passes[0] = read;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    FrameComputePass    write;
    ComputeBindingDraft writeBindings;
    write.shader = AnalysisShader(ShaderResourceType::STORAGE_BUFFER);
    writeBindings.buffers.push_back({0, 0, {{1, 0}, 16, 16}, 0, FrameAccessMode::WRITE});
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(write, writeBindings)));
    data.passes.insert(data.passes.begin(), write);
    const auto analyzed = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analyzed).livePasses, (std::vector<uint32_t>{0, 1}));
    for (const auto kind : {FrameBufferBindingKind::REFLECTED, static_cast<FrameBufferBindingKind>(255)}) {
        read.buffers[0].kind = kind;
        data.passes[1]       = read;
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    }
    read.buffers[0].kind   = FrameBufferBindingKind::UNIFORM;
    read.buffers[0].access = FrameAccessMode::WRITE;
    data.passes[1]         = read;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    data.passes.pop_back();
    auto &changed                   = std::get<FrameComputePass>(data.passes[0]);
    auto  changedBindings           = ResolveComputeBindings(changed);
    changedBindings.buffers[0].kind = FrameBufferBindingKind::UNIFORM;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(changed, std::move(changedBindings))));
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));

    data                   = ComputeBufferData();
    data.buffers[0].buffer = {};
    data.buffers[0].initializedRanges.clear();
    data.buffers[0].transient = Buffer::Descriptor{64, BufferUsageFlagBit::UNIFORM, MemoryType::GPU_ONLY};
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(write, writeBindings)));
    data.passes[0] = write;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}

TEST(FrameRasterAnalysis, DepthOnlyContentsAndSampledScalarContract)
{
    FrameGraphData  data;
    FrameGraphImage depth;
    depth.transient            = true;
    depth.final                = ImageLayout::GENERAL;
    depth.descriptor.extent    = {8, 8, 1};
    depth.descriptor.mipLevels = 2;
    depth.descriptor.format    = PixelFormat::D32;
    depth.descriptor.usage     = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
    data.images.push_back(depth);
    auto color                 = depth;
    color.descriptor.mipLevels = 1;
    color.descriptor.format    = PixelFormat::RGBA8_UNORM;
    color.descriptor.usage     = ImageUsageFlagBit::RENDER_TARGET;
    data.images.push_back(color);
    FrameRasterPass write;
    write.depth = RasterDepthAttachment{{1, 0}};
    data.passes.emplace_back(write);
    FrameRasterPass sample;
    sample.color = {1, 1};
    RasterDraw     draw;
    auto          *shader = new AnalysisComputeShader();
    ShaderResource resource;
    resource.type    = ShaderResourceType::SAMPLED_IMAGE;
    resource.texture = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 1, false, false};
    shader->reflection.resources.push_back(resource);
    draw.shader              = ShaderPtr(shader);
    draw.command.vertexCount = 3;
    RasterBindingDraft drawBindings;
    drawBindings.images = {{0, 0, {1, 0}, {ImageViewType::VIEW_2D, 0, 1, 0, 1}}};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(drawBindings))));
    sample.draws.push_back(draw);
    data.passes.emplace_back(sample);
    data.imageExports.push_back({1, 1});
    const auto analyze = [&] { return AnalyzeFrameGraph(FrozenFrameGraph(1, data)); };
    auto       result  = analyze();
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(result));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(result).livePasses, (std::vector<uint32_t>{0, 1}));
    shader->reflection.resources[0].texture.components = 4;
    EXPECT_TRUE(std::holds_alternative<FrameError>(analyze()));
    shader->reflection.resources[0].texture.components     = 1;
    std::get<FrameRasterPass>(data.passes[0]).depth->store = StoreOp::DONT_CARE;
    EXPECT_TRUE(std::holds_alternative<FrameError>(analyze()));
    data.passes[0]                         = write;
    auto &changed                          = std::get<FrameRasterPass>(data.passes[1]).draws[0];
    auto  changedBindings                  = ResolveRasterBindings(changed);
    changedBindings.images[0].view.baseMip = 1;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(changed, std::move(changedBindings))));
    EXPECT_TRUE(std::holds_alternative<FrameError>(analyze()));
    data.passes[1] = sample;
    // Fetching a writable depth attachment is disallowed.
    std::get<FrameRasterPass>(data.passes[0]).inputAttachments = {RasterInputAttachment{0, GraphImageHandle{1, 1}, {}}};
    EXPECT_TRUE(std::holds_alternative<FrameError>(analyze()));
    std::get<FrameRasterPass>(data.passes[0]).inputAttachments.clear();
    data.passes[0] = FrameRasterPass{};
    EXPECT_TRUE(std::holds_alternative<FrameError>(analyze()));
    data.passes[0]                                  = write;
    std::get<FrameRasterPass>(data.passes[0]).color = {1, 99};
    EXPECT_TRUE(std::holds_alternative<FrameError>(analyze()));
    depth.descriptor.samples = SampleCount::X4;
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveRasterImageView({}, depth.descriptor)));
}

TEST(FrameComputeAnalysis, ConflictingKindsAreRejectedAtNativeStateGranularity)
{
    for (bool custom : {false, true}) {
        SCOPED_TRACE(custom);
        auto data = ComputeBufferData();
        data.buffers[0].initializedRanges.clear();
        data.buffers[0].initialized = true;
        FrameComputePass    pass;
        ComputeBindingDraft passBindings;
        auto               *shader = new AnalysisComputeShader();
        ShaderResource      uniform;
        uniform.type = ShaderResourceType::UNIFORM_BUFFER;
        ShaderResource storage;
        storage.type                 = ShaderResourceType::STORAGE_BUFFER;
        storage.binding              = 1;
        storage.access               = ShaderResourceAccess::READ_ONLY;
        storage.bufferKind           = ShaderBufferKind::STRUCTURED;
        storage.elementStride        = 16;
        shader->reflection.resources = {uniform, storage};
        pass.shader                  = ShaderPtr(shader);
        pass.sideEffect              = true;
        passBindings.buffers         = {{0, 0, {{1, 0}, 0, 16}, 0, FrameAccessMode::READ, FrameBufferBindingKind::UNIFORM},
                                        {0, 1, {{1, 0}, 32, 16}, 0, FrameAccessMode::READ, FrameBufferBindingKind::STORAGE,
                                         ShaderResourceAccess::READ_ONLY, ShaderBufferKind::STRUCTURED, 16}};
        auto assign                  = [&] {
            if (custom) {
                FrameCustomPass callback;
                callback.encoder    = std::make_shared<AnalysisCustomEncoder>();
                callback.sideEffect = true;
                callback.buffers    = passBindings.buffers;
                callback.images     = passBindings.images;
                data.passes[0]      = callback;
            } else {
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(pass, passBindings)));
                data.passes[0] = pass;
            }
        };
        assign();
        EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
        shader->reflection.resources[1].access = ShaderResourceAccess::READ_WRITE;
        passBindings.buffers[1].resourceAccess = ShaderResourceAccess::READ_WRITE;
        assign();
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
        std::reverse(passBindings.buffers.begin(), passBindings.buffers.end());
        assign();
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
        passBindings.buffers[1].kind                  = FrameBufferBindingKind::STORAGE;
        passBindings.buffers[1].resourceAccess        = ShaderResourceAccess::READ_WRITE;
        passBindings.buffers[1].bufferKind            = ShaderBufferKind::STRUCTURED;
        passBindings.buffers[1].elementStride         = 16;
        shader->reflection.resources[0].type          = ShaderResourceType::STORAGE_BUFFER;
        shader->reflection.resources[0].access        = ShaderResourceAccess::READ_WRITE;
        shader->reflection.resources[0].bufferKind    = ShaderBufferKind::STRUCTURED;
        shader->reflection.resources[0].elementStride = 16;
        assign();
        EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));

        FrameGraphImage image;
        image.image                = ImagePtr(new Image());
        image.descriptor.extent    = {4, 4, 1};
        image.descriptor.format    = PixelFormat::RGBA8_UNORM;
        image.descriptor.mipLevels = 2;
        image.descriptor.usage     = ImageUsageFlagBit::STORAGE | ImageUsageFlagBit::SAMPLED;
        image.initial = image.final = ImageLayout::GENERAL;
        image.initialized           = true;
        data.images.push_back(image);
        passBindings.buffers.clear();
        shader->reflection.resources[0].type = ShaderResourceType::SAMPLED_IMAGE;
        shader->reflection.resources[1].type = ShaderResourceType::STORAGE_IMAGE;
        for (auto &resource : shader->reflection.resources)
            resource.texture.dimension = ShaderTextureDimension::D2;
        RasterImageView view;
        view.mipCount       = 1;
        passBindings.images = {{0, 0, {1, 0}, view, FrameAccessMode::READ, FrameImageBindingKind::SAMPLED},
                               {0, 1, {1, 0}, view, FrameAccessMode::READ, FrameImageBindingKind::STORAGE}};
        assign();
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
        passBindings.images[1].view.baseMip = 1;
        assign();
        EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
        passBindings.images[0].kind          = FrameImageBindingKind::STORAGE;
        shader->reflection.resources[0].type = ShaderResourceType::STORAGE_IMAGE;
        passBindings.images[1].view.baseMip  = 0;
        assign();
        EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    }
}

TEST(FrameBuildLifetime, BuilderCannotResetWhileFrozenGraphIsBorrowed)
{
    FrameGraphBuilder                     builder;
    auto                                  graph    = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    const auto                            id       = graph->GetId();
    auto                                  borrower = graph;
    std::weak_ptr<const FrozenFrameGraph> weak     = graph;
    graph.reset();
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Reset()));
    EXPECT_EQ(builder.GetId(), id);
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Freeze()));
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.KeepAlive({})));
    borrower.reset();
    EXPECT_TRUE(weak.expired());
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Freeze()));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Reset()));
    graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    EXPECT_NE(id, graph->GetId());
}

TEST(FrameBuildLifetime, FrozenGraphOwnsPayloadAfterBuilderDestruction)
{
    auto                                    payload = std::make_shared<const uint32_t>(42);
    std::weak_ptr<const uint32_t>           weak    = payload;
    std::shared_ptr<const FrozenFrameGraph> graph;
    {
        FrameGraphBuilder builder;
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.KeepAlive(payload)));
        graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    }
    payload.reset();
    EXPECT_FALSE(weak.expired());
    graph.reset();
    EXPECT_TRUE(weak.expired());
}

TEST(FrameBuildLifetime, ImageExportDeduplicatesFullHandlesBeforeBudgetButAfterSealing)
{
    FrameGraphBuilder builder;
    Image::Descriptor descriptor;
    descriptor.extent = {1, 1, 1};
    descriptor.format = PixelFormat::RGBA8_UNORM;
    descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET;
    GraphImageHandle first;
    for (uint32_t i = 0; i < MAX_GRAPH_EXPORTS; ++i) {
        const auto created = builder.CreateTransient(descriptor);
        ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(created));
        const auto handle = std::get<GraphImageHandle>(created);
        if (i == 0)
            first = handle;
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(handle)));
    }
    EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(first)));
    auto foreign = first;
    ++foreign.graph;
    const auto rejected = builder.Export(foreign);
    ASSERT_TRUE(std::holds_alternative<FrameError>(rejected));
    EXPECT_EQ(std::get<FrameError>(rejected).code, FrameErrorCode::OUT_OF_MEMORY);
    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    EXPECT_EQ(graph->GetData().imageExports.size(), MAX_GRAPH_EXPORTS);
    const auto sealed = builder.Export(first);
    ASSERT_TRUE(std::holds_alternative<FrameError>(sealed));
    EXPECT_EQ(std::get<FrameError>(sealed).code, FrameErrorCode::INVALID_STATE);
}

TEST(FrameBuildLifetime, CacheEvictionPreservesBorrowersAndDoesNotCacheFailures)
{
    FrameObjectCache<uint32_t, std::shared_ptr<int>> cache(2);
    uint32_t                                         creates = 0;
    auto                                             acquire = [&](uint32_t key) {
        return cache.Acquire(key, [&]() -> std::variant<FrameError, std::shared_ptr<int>> {
            ++creates;
            return std::make_shared<int>(key);
        });
    };
    auto pinned = std::get<std::shared_ptr<int>>(acquire(1));
    EXPECT_EQ(std::get<std::shared_ptr<int>>(acquire(1)), pinned);
    auto               second     = std::get<std::shared_ptr<int>>(acquire(2));
    std::weak_ptr<int> weakSecond = second;
    second.reset();
    acquire(1);
    acquire(3);
    EXPECT_TRUE(weakSecond.expired());
    EXPECT_EQ(creates, 3u);
    cache.Clear();
    EXPECT_EQ(*pinned, 1);
    auto failed = cache.Acquire(4, []() -> std::variant<FrameError, std::shared_ptr<int>> { return FrameError{FrameErrorCode::COMPILE_FAILED}; });
    EXPECT_TRUE(std::holds_alternative<FrameError>(failed));
    EXPECT_EQ(*std::get<std::shared_ptr<int>>(acquire(4)), 4);
    EXPECT_EQ(creates, 4u);
}

TEST(FrameGraphImports, BufferByteRangesNormalizeAndDeduplicatePhysicalImports)
{
    FrameGraphBuffer input{BufferPtr(new ContentBuffer()), 64};
    input.initializedRanges = {{16, 16}, {0, 8}, {8, 12}, {48, 16}};
    FrameGraphBuilder builder;
    const auto        first = builder.Import(input);
    ASSERT_TRUE(std::holds_alternative<GraphBufferHandle>(first));
    EXPECT_EQ(std::get<std::vector<BufferContentRange>>(ResolveInitializedBufferContents(input)),
              (std::vector<BufferContentRange>{{0, 32}, {48, 16}}));
    auto equivalent              = input;
    equivalent.initializedRanges = {{48, 16}, {0, 32}};
    EXPECT_EQ(std::get<GraphBufferHandle>(builder.Import(equivalent)), std::get<GraphBufferHandle>(first));
    for (uint32_t fault = 0; fault < 4; ++fault) {
        auto conflict = input;
        if (fault == 0)
            conflict.initializedRanges.push_back({32, 16});
        else if (fault == 1)
            conflict.initializedRanges.pop_back();
        else if (fault == 2)
            conflict.final = CopyBufferState::COPY_SOURCE;
        else
            conflict.size = 32;
        EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(conflict)));
    }
    auto full              = input;
    full.initializedRanges = {{0, 32}, {32, 32}};
    FrameGraphBuilder other;
    const auto        whole = other.Import(full.buffer, full.initial, full.final, true);
    EXPECT_EQ(std::get<GraphBufferHandle>(other.Import(full)), std::get<GraphBufferHandle>(whole));
    const auto frozen = std::get<std::shared_ptr<const FrozenFrameGraph>>(builder.Freeze());
    EXPECT_EQ(frozen->GetData().buffers.size(), 1u);
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(input)));
}

TEST(FrameGraphImports, BufferInitialRangesRejectOverflowContradictionsAndExcessDeclarations)
{
    FrameGraphBuffer input{BufferPtr(new ContentBuffer()), 64};
    for (uint32_t fault = 0; fault < 9; ++fault) {
        auto invalid              = input;
        invalid.initializedRanges = {{0, 4}};
        if (fault == 0)
            invalid.initializedRanges = {{0, 0}};
        else if (fault == 1)
            invalid.initializedRanges = {{64, 4}};
        else if (fault == 2)
            invalid.initializedRanges = {{4, UINT64_MAX}};
        else if (fault == 3)
            invalid.initializedRanges = {{UINT64_MAX, 8}};
        else if (fault == 4)
            invalid.initialized = true;
        else if (fault == 5)
            invalid.transient = Buffer::Descriptor{64, BufferUsageFlagBit::TRANSFER_DST};
        else if (fault == 6)
            invalid.initializedRanges.assign(MAX_BUFFER_INITIAL_RANGES + 1, {0, 4});
        else if (fault == 7)
            invalid.size = 0;
        else
            invalid.initial = static_cast<CopyBufferState>(255);
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedBufferContents(invalid))) << fault;
        FrameGraphBuilder builder;
        EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(invalid))) << fault;
        FrameGraphData data;
        data.buffers.push_back(invalid);
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data)))) << fault;
    }
    input.size              = UINT64_MAX;
    input.initializedRanges = {{UINT64_MAX - 3, 3}, {0, 1}};
    EXPECT_TRUE(std::holds_alternative<std::vector<BufferContentRange>>(ResolveInitializedBufferContents(input)));
    input.initializedRanges.assign(MAX_BUFFER_INITIAL_RANGES, {0, 1});
    EXPECT_EQ(std::get<std::vector<BufferContentRange>>(ResolveInitializedBufferContents(input)), (std::vector<BufferContentRange>{{0, 1}}));
}

TEST(FrameGraphImports, BufferByteHolesRejectCopyImageVertexIndexUniformAndExportReads)
{
    for (uint32_t kind = 0; kind < 6; ++kind) {
        FrameGraphData   data;
        FrameGraphBuffer input{BufferPtr(new ContentBuffer()), 64};
        input.initializedRanges = {{0, 16}, {17, 47}};
        data.buffers.push_back(input);
        data.buffers.push_back({BufferPtr(new ContentBuffer()), 64});
        FrameGraphImage target;
        target.image             = ImagePtr(new Image());
        target.descriptor.extent = {2, 2, 1};
        target.descriptor.format = PixelFormat::RGBA8_UNORM;
        target.descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_DST;
        data.images.push_back(target);
        if (kind == 0) {
            data.passes.push_back(BufferCopyPass{{1, 0}, {1, 1}, 8, 0, 16, true});
        } else if (kind == 1) {
            BufferImageCopyPass copy;
            copy.buffer              = {1, 0};
            copy.image               = {1, 0};
            copy.region.bufferOffset = 8;
            copy.region.subRange     = {0, 0, 1, AspectFlagBit::COLOR_BIT};
            copy.region.imageExtent  = {2, 2, 1};
            copy.sideEffect          = true;
            data.passes.push_back(copy);
        } else if (kind == 5) {
            data.exports.push_back({{1, 0}, 0, 64});
        } else {
            RasterDraw draw;
            draw.shader  = kind == 4 ? AnalysisShader(ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) : ShaderPtr(new Shader());
            draw.command = {3, 1, 0, 0};
            if (kind == 2)
                draw.vertices.push_back({{{1, 0}, 0, 24}, 8});
            else if (kind == 3)
                draw.indexed = RasterIndexedDraw{{{1, 0}, 8, 16}, IndexType::U32, {3, 1, 0, 0, 0}};
            else {
                RasterBindingDraft bindings;
                bindings.uniforms.push_back({0, 0, {{1, 0}, 0, 16}, 8});
                ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetRasterBindings(draw, std::move(bindings))));
            }
            FrameRasterPass raster;
            raster.color      = {1, 0};
            raster.sideEffect = true;
            raster.draws.push_back(draw);
            data.passes.push_back(raster);
        }
        const auto rejected = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
        ASSERT_TRUE(std::holds_alternative<FrameError>(rejected)) << kind;
        EXPECT_NE(std::get<FrameError>(rejected).message.find("undefined contents"), std::string::npos) << kind;
        data.buffers.front().initializedRanges.push_back({16, 1});
        EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data)))) << kind;
    }
}

TEST(FrameGraphImports, PartialByteImportsDoNotKeepDeadWritersOrDefineTransientAliases)
{
    FrameGraphData data;
    data.buffers.push_back({BufferPtr(new ContentBuffer()), 64});
    data.buffers.back().initializedRanges = {{0, 32}};
    data.buffers.push_back({BufferPtr(new ContentBuffer()), 64});
    data.buffers.push_back({BufferPtr(new ContentBuffer()), 64});
    data.buffers.push_back({BufferPtr(new ContentBuffer()), 64, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true});
    data.passes.push_back(BufferCopyPass{{1, 1}, {1, 0}, 0, 32, 32});
    data.passes.push_back(BufferCopyPass{{1, 3}, {1, 0}, 32, 32, 32});
    data.passes.push_back(BufferCopyPass{{1, 0}, {1, 2}, 0, 0, 64, true});
    const auto analysis = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analysis));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analysis).livePasses, (std::vector<uint32_t>{1, 2}));
    data.buffers.front().buffer    = {};
    data.buffers.front().transient = Buffer::Descriptor{64, BufferUsageFlagBit::TRANSFER_SRC | BufferUsageFlagBit::TRANSFER_DST};
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}
