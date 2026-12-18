//
// Created on 2026/10/27.
//

#include "AuroraTestHelper.h"
#include "RendererRuntime.h"
#include "ShaderArtifactTestHelper.h"
#include "graph/FrameComposer.h"
#include "graph/FrameFeatureRegistry.h"
#include "resource/ResourceCatalog.h"

#include <array>
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/renderer/RendererProvider.h>
#include <cstring>
#include <deque>
#include <type_traits>

using namespace sky;
using namespace sky::aurora;

namespace {
    class CompositionShader final : public Shader {
    public:
        CompositionShader(Device *owner, ShaderReflection source) : owner(owner), reflection(std::move(source))
        {
        }
        const Device *GetDevice() const noexcept override
        {
            return owner;
        }
        const ShaderReflection &GetReflection() const override
        {
            return reflection;
        }
        bool InitializeNames()
        {
            return BuildShaderParameterTable(reflection, 123, {}, parameters, error);
        }
        Device          *owner;
        ShaderReflection reflection;
        std::string      error;
    };
    ShaderReflection UniformReflection()
    {
        ShaderResource resource;
        resource.name             = "Pass";
        resource.type             = ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
        resource.set              = 1;
        resource.stages           = ShaderStageFlagBit::FS;
        resource.declarationOwner = "test/framegraph-composition";
        ShaderBlockMember field{
            .name = "gain", .offset = 0, .size = 4, .scalarType = ShaderScalarType::FLOAT, .kind = ShaderTypeKind::SCALAR, .alignment = 4};
        ShaderReflection reflection;
        reflection.resources      = {resource};
        reflection.declarations   = reflection.resources;
        reflection.blocks         = {{"Pass", "PassData", 1, 0, 16, {field}, 16}};
        reflection.declaredBlocks = reflection.blocks;
        reflection.kind           = ShaderReflectionKind::PROGRAM;
        reflection.complete       = true;
        reflection.stages         = ShaderStageFlagBit::FS;
        reflection.bindingModel   = ShaderBindingModel::VULKAN_DESCRIPTORS;
        reflection.nativeBindings = {{1, 0, ShaderStageFlagBit::FS, 0, ShaderNativeCategory::DESCRIPTOR, 1, 1}};
        return reflection;
    }
    class FrameGraphComposition : public testing::Test {
    protected:
        void SetUp() override
        {
#if defined(SKY_PLATFORM_MACOS) || defined(SKY_PLATFORM_IOS)
            constexpr auto api = API::METAL;
#else
            constexpr auto api = API::VULKAN;
#endif
            Instance::Get()->Init({"FrameGraphComposition", "SkyEngine", true, api});
            device = Instance::Get()->GetDevice();
            ASSERT_TRUE(device);
            DeviceFrameContextInitInfo info;
            info.allocations.uniformBytes = device->GetCapability().minUniformBufferOffsetAlignment;
            context.reset(device->CreateFrameContext(info));
            ASSERT_TRUE(context);
            const auto begun = context->TryBeginSlot();
            ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
            inputs.lease = std::get<DeviceFrameLease>(begun);
        }
        void TearDown() override
        {
            context.reset();
            Instance::Destroy();
        }
        Device                             *device = nullptr;
        std::unique_ptr<DeviceFrameContext> context;
        FrameBuildInputs                    inputs;
    };
} // namespace

TEST_F(FrameGraphComposition, SharedParameterGroupsDoNotExhaustTheUniformBudget)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    auto              reflection     = UniformReflection();
    auto             *implementation = new CompositionShader(device, reflection);
    ShaderPtr         shader(implementation);
    ASSERT_TRUE(implementation->InitializeNames()) << implementation->error;
    PassResourceBindings pass(reflection);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(pass.Data(Name("Pass.gain"), MakeShaderData(0.25f))));
    const PassResourceBindings *groups[]{&pass};
    RasterDraw                  first, second;
    first.shader = second.shader = shader;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(PassResourceBindings::Apply(composer, first, groups)));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(PassResourceBindings::Apply(composer, second, groups)));
    EXPECT_EQ(first.groups[1].group, second.groups[1].group);
    const auto firstBindings  = ResolveRasterBindings(first);
    const auto secondBindings = ResolveRasterBindings(second);
    ASSERT_EQ(firstBindings.uniforms.size(), 1u);
    ASSERT_EQ(secondBindings.uniforms.size(), 1u);
    EXPECT_EQ(firstBindings.uniforms[0].dynamicOffset, secondBindings.uniforms[0].dynamicOffset);

    PassResourceBindings changed(reflection);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(changed.Data(Name("Pass.gain"), MakeShaderData(0.75f))));
    const PassResourceBindings *changedGroups[]{&changed};
    const auto                  previous = second.groups[1].group;
    const auto                  failed   = PassResourceBindings::Apply(composer, second, changedGroups);
    ASSERT_TRUE(std::holds_alternative<FrameError>(failed));
    EXPECT_EQ(std::get<FrameError>(failed).code, FrameErrorCode::OUT_OF_MEMORY);
    EXPECT_EQ(second.groups[1].group, previous);

    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(inputs.lease)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(PassResourceBindings::Apply(composer, second, groups)));
}

TEST_F(FrameGraphComposition, ShaderLayoutIdentityPreventsParameterGroupReuse)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    const auto        reflection   = UniformReflection();
    auto             *firstShader  = new CompositionShader(device, reflection);
    auto             *secondShader = new CompositionShader(device, reflection);
    ShaderPtr         firstOwner(firstShader), secondOwner(secondShader);
    ASSERT_TRUE(firstShader->InitializeNames());
    ASSERT_TRUE(secondShader->InitializeNames());
    ShaderParameterTransactionState state;
    state.fields[0]["gain"] = MakeShaderData(0.5f);
    const auto first        = composer.MaterializeParameters(firstOwner, 1, state, {});
    const auto second       = composer.MaterializeParameters(secondOwner, 1, state, {});
    ASSERT_TRUE(std::holds_alternative<FrameBindingGroupUse>(first));
    ASSERT_TRUE(std::holds_alternative<FrameBindingGroupUse>(second));
    EXPECT_NE(std::get<FrameBindingGroupUse>(first).group, std::get<FrameBindingGroupUse>(second).group);
    EXPECT_EQ(std::get<FrameBindingGroupUse>(first).group->GetData().layoutOwner.Get(), firstShader);
    EXPECT_EQ(std::get<FrameBindingGroupUse>(second).group->GetData().layoutOwner.Get(), secondShader);
}

TEST_F(FrameGraphComposition, FeatureCanDeclareGpuOnlyComputeStorageWithoutAnUpload)
{
    FrameGraphBuilder       builder;
    FrameComposer           composer(*device, *context, builder, inputs);
    FrameGraphDeclarations &graph = composer;
    Buffer::Descriptor      descriptor;
    descriptor.size    = 32;
    descriptor.memory  = MemoryType::GPU_ONLY;
    descriptor.usage   = BufferUsageFlagBit::STORAGE;
    const auto created = graph.CreateBuffer(descriptor);
    ASSERT_TRUE(std::holds_alternative<GraphBufferHandle>(created));
    const auto       buffer = std::get<GraphBufferHandle>(created);
    ShaderReflection reflection;
    ShaderResource   output;
    output.type          = ShaderResourceType::STORAGE_BUFFER;
    output.bufferKind    = ShaderBufferKind::STRUCTURED;
    output.elementStride = 4;
    output.access        = ShaderResourceAccess::READ_WRITE;
    output.stages        = ShaderStageFlagBit::CS;
    reflection.resources = {output};
    FrameComputePass compute;
    compute.shader = new CompositionShader(device, reflection);
    ComputeBindingDraft bindings;
    bindings.buffers.push_back({0, 0, {buffer, 0, 32}, 0, FrameAccessMode::WRITE});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(SetComputeBindings(compute, std::move(bindings))));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(graph.Compute(std::move(compute))));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(graph.Export(GraphBufferExport{buffer, 0, 32})));
    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &data = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen)->GetData();
    ASSERT_EQ(data.buffers.size(), 1u);
    EXPECT_TRUE(data.buffers[0].transient);
    EXPECT_FALSE(data.buffers[0].buffer);
    ASSERT_EQ(data.passes.size(), 1u);
    EXPECT_TRUE(std::holds_alternative<FrameComputePass>(data.passes[0]));
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(*std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen))));
}

TEST_F(FrameGraphComposition, CachedExternalUniformCanReturnToTheDefaultDynamicOffset)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    auto             *implementation = new CompositionShader(device, UniformReflection());
    ShaderPtr         shader(implementation);
    ASSERT_TRUE(implementation->InitializeNames());
    ShaderParameterTransactionState state;
    state.resources[{0, 0}] = {0, 0, 0, ShaderResourceType::UNIFORM_BUFFER_DYNAMIC};
    RasterBindingDraft resources;
    resources.uniforms = {{1, 0, {{7, 0}, 0, 16}, 256}};
    const auto first   = composer.MaterializeParameters(shader, 1, state, resources);
    ASSERT_TRUE(std::holds_alternative<FrameBindingGroupUse>(first));
    resources.uniforms.front().dynamicOffset = 0;
    const auto second                        = composer.MaterializeParameters(shader, 1, state, resources);
    ASSERT_TRUE(std::holds_alternative<FrameBindingGroupUse>(second));
    EXPECT_EQ(std::get<FrameBindingGroupUse>(first).group, std::get<FrameBindingGroupUse>(second).group);
    EXPECT_TRUE(std::get<FrameBindingGroupUse>(second).bufferUses.empty());
    EXPECT_EQ(std::get<FrameBindingGroupUse>(first).bufferUses.front().dynamicOffset, 256u);
}

TEST_F(FrameGraphComposition, MismatchedParameterResourcesFailBeforeUniformAllocation)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    auto              reflection = UniformReflection();
    ShaderResource    image;
    image.name             = "Input";
    image.set              = 1;
    image.binding          = 1;
    image.type             = ShaderResourceType::SAMPLED_IMAGE;
    image.texture          = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 4};
    image.stages           = ShaderStageFlagBit::FS;
    image.declarationOwner = "test/framegraph-composition";
    reflection.resources.push_back(image);
    reflection.declarations.push_back(image);
    reflection.nativeBindings.push_back({1, 1, ShaderStageFlagBit::FS, 1, ShaderNativeCategory::DESCRIPTOR, 1, 1});
    auto     *implementation = new CompositionShader(device, reflection);
    ShaderPtr shader(implementation);
    ASSERT_TRUE(implementation->InitializeNames()) << implementation->error;
    ShaderParameterTransactionState state;
    state.fields[0]["gain"] = MakeShaderData(0.5f);
    state.resources[{1, 0}] = {1, 0, 0, ShaderResourceType::SAMPLED_IMAGE};
    const auto before       = context->AvailableFrameBufferBytes(inputs.lease, FrameBufferKind::UNIFORM);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(before));
    RasterBindingDraft resources;
    resources.images    = {{1, 2, {7, 0}, {}}};
    const auto rejected = composer.MaterializeParameters(shader, 1, state, resources);
    ASSERT_TRUE(std::holds_alternative<FrameError>(rejected));
    EXPECT_EQ(std::get<FrameError>(rejected).code, FrameErrorCode::INVALID_ARGUMENT);
    const auto after = context->AvailableFrameBufferBytes(inputs.lease, FrameBufferKind::UNIFORM);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(after));
    EXPECT_EQ(std::get<uint64_t>(before), std::get<uint64_t>(after));

    resources.images.front().binding = 1;
    ASSERT_TRUE(std::holds_alternative<FrameBindingGroupUse>(composer.MaterializeParameters(shader, 1, state, resources)));
    state.fields[31]["unused"] = MakeShaderData(0.5f);
    const auto unused          = composer.MaterializeParameters(shader, 1, state, resources);
    ASSERT_TRUE(std::holds_alternative<FrameError>(unused));
    EXPECT_EQ(std::get<FrameError>(unused).code, FrameErrorCode::INVALID_ARGUMENT);
}

TEST_F(FrameGraphComposition, PersistentBufferImportKeepsOwnershipAndRejectsConflicts)
{
    FrameGraphBuilder  builder;
    FrameComposer      composer(*device, *context, builder, inputs);
    Buffer::Descriptor descriptor;
    descriptor.size   = 64;
    descriptor.memory = MemoryType::GPU_ONLY;
    descriptor.usage  = BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_DST;
    BufferPtr persistent(device->CreateBuffer(descriptor));
    ASSERT_TRUE(persistent);
    BufferPtr alias = persistent;

    const auto imported = composer.ImportBuffer(persistent, CopyBufferState::COMMON, CopyBufferState::COMMON, false);
    ASSERT_TRUE(std::holds_alternative<GraphBufferHandle>(imported));
    const auto handle = std::get<GraphBufferHandle>(imported);
    persistent        = nullptr;

    const auto duplicate = composer.ImportBuffer(alias, CopyBufferState::COMMON, CopyBufferState::COMMON, false);
    ASSERT_TRUE(std::holds_alternative<GraphBufferHandle>(duplicate));
    EXPECT_EQ(std::get<GraphBufferHandle>(duplicate).index, handle.index);

    const auto conflict = composer.ImportBuffer(alias, CopyBufferState::COMMON, CopyBufferState::COMMON, true);
    ASSERT_TRUE(std::holds_alternative<FrameError>(conflict));
    EXPECT_EQ(std::get<FrameError>(conflict).code, FrameErrorCode::INVALID_ARGUMENT);

    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &data = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen)->GetData();
    ASSERT_EQ(data.buffers.size(), 1u);
    EXPECT_TRUE(data.buffers[0].buffer);
    EXPECT_FALSE(data.buffers[0].transient);
}

TEST_F(FrameGraphComposition, OutputExportsAreExplicitAndRepeatedPublicationKeepsTheFinalContents)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    Image::Descriptor descriptor;
    descriptor.extent  = {1, 1, 1};
    descriptor.format  = PixelFormat::RGBA8_UNORM;
    descriptor.usage   = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
    const auto created = composer.CreateImage(descriptor);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(created));
    const auto       image = std::get<GraphImageHandle>(created);
    const ViewportId viewport{1, 1};
    composer.AddOutput({{viewport, 0, {1, 1}, descriptor.format}, image, 7}, true);
    FrameRasterPass first;
    first.color = image;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Raster(first)));
    EXPECT_FALSE(composer.GetOutput(viewport)->exportRequested);
    EXPECT_FALSE(composer.ResolveViewOutput({viewport, 7}));
    for (uint32_t i = 0; i < 300; ++i)
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Export(image)));
    EXPECT_TRUE(composer.GetOutput(viewport)->exportRequested);
    EXPECT_EQ(composer.ResolveViewOutput({viewport, 7}), image);
    EXPECT_FALSE(composer.ResolveViewOutput({viewport, 8}));
    EXPECT_FALSE(composer.ResolveViewOutput({{1, 2}, 7}));
    FrameRasterPass second;
    second.color = image;
    second.load  = composer.GetOutput(viewport)->exportRequested ? LoadOp::LOAD : LoadOp::CLEAR;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Raster(second)));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Export(image)));
    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    EXPECT_EQ(graph->GetData().imageExports.size(), 1u);
    const auto analyzed = AnalyzeFrameGraph(*graph);
    ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
    EXPECT_EQ(std::get<FrameGraphAnalysis>(analyzed).livePasses, (std::vector<uint32_t>{0, 1}));
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.Export(image)));
}

TEST_F(FrameGraphComposition, CopyAndMultisampleResolveCanPublishOutputWithoutADirectRasterWrite)
{
    for (const bool resolve : {false, true}) {
        SCOPED_TRACE(resolve);
        FrameGraphBuilder builder;
        FrameComposer     composer(*device, *context, builder, inputs);
        Image::Descriptor descriptor;
        descriptor.extent = {1, 1, 1};
        descriptor.format = PixelFormat::RGBA8_UNORM;
        descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_DST;
        const auto target = composer.CreateImage(descriptor);
        ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(target));
        const auto       image = std::get<GraphImageHandle>(target);
        const ViewportId viewport{1, 1};
        composer.AddOutput({{viewport, 0, {1, 1}, descriptor.format}, image}, false);
        if (resolve) {
            descriptor.samples = SampleCount::X4;
            descriptor.usage   = ImageUsageFlagBit::RENDER_TARGET;
            const auto source  = composer.CreateImage(descriptor);
            ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(source));
            FrameRasterPass pass;
            pass.color        = std::get<GraphImageHandle>(source);
            pass.store        = StoreOp::DONT_CARE;
            pass.colorResolve = RasterColorResolve{image};
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Raster(std::move(pass))));
        } else {
            const std::array<std::byte, 4> bytes{};
            const auto                     upload = composer.Upload(bytes, BufferUsageFlagBit::VERTEX | BufferUsageFlagBit::TRANSFER_SRC);
            ASSERT_TRUE(std::holds_alternative<RasterBufferRange>(upload));
            const auto          source = std::get<RasterBufferRange>(upload);
            BufferImageCopyPass copy;
            copy.buffer              = source.buffer;
            copy.image               = image;
            copy.region.bufferOffset = source.offset;
            copy.region.subRange     = {0, 0, 1, AspectFlagBit::COLOR_BIT};
            copy.region.imageExtent  = {1, 1, 1};
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Copy(copy)));
        }
        EXPECT_FALSE(composer.GetOutput(viewport)->exportRequested);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Export(image)));
        EXPECT_TRUE(composer.GetOutput(viewport)->exportRequested);
        const auto frozen = builder.Freeze();
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
        const auto graph    = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
        const auto analyzed = AnalyzeFrameGraph(*graph);
        ASSERT_TRUE(std::holds_alternative<FrameGraphAnalysis>(analyzed));
        EXPECT_EQ(std::get<FrameGraphAnalysis>(analyzed).livePasses.size(), resolve ? 1u : 2u);
        const auto compiled = context->Compile(inputs.lease, graph);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled))
            << (std::holds_alternative<FrameError>(compiled) ? std::get<FrameError>(compiled).message : "No compiled output");
    }
}

TEST_F(FrameGraphComposition, ExportIntentDoesNotValidateUndefinedDiscardedOrPrematurelyReadContents)
{
    for (uint32_t fault = 0; fault < 4; ++fault) {
        SCOPED_TRACE(fault);
        FrameGraphBuilder builder;
        FrameComposer     composer(*device, *context, builder, inputs);
        Image::Descriptor descriptor;
        descriptor.extent  = {2, 2, 1};
        descriptor.format  = PixelFormat::RGBA8_UNORM;
        descriptor.usage   = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_DST;
        const auto created = composer.CreateImage(descriptor);
        ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(created));
        const auto       image = std::get<GraphImageHandle>(created);
        const ViewportId viewport{1, 1};
        composer.AddOutput({{viewport, 0, {2, 2}, descriptor.format}, image}, true);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Export(image)));
        EXPECT_TRUE(composer.GetOutput(viewport)->exportRequested);
        if (fault == 1 || fault == 2) {
            FrameRasterPass pass;
            pass.color = image;
            if (fault == 1)
                pass.store = StoreOp::DONT_CARE;
            else {
                pass.load       = LoadOp::LOAD;
                pass.sideEffect = true;
            }
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Raster(pass)));
            if (fault == 2) {
                pass.load       = LoadOp::CLEAR;
                pass.sideEffect = false;
                ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Raster(pass)));
            }
        } else if (fault == 3) {
            const std::array<std::byte, 4> bytes{};
            const auto                     upload = composer.Upload(bytes, BufferUsageFlagBit::VERTEX | BufferUsageFlagBit::TRANSFER_SRC);
            ASSERT_TRUE(std::holds_alternative<RasterBufferRange>(upload));
            const auto          source = std::get<RasterBufferRange>(upload);
            BufferImageCopyPass copy;
            copy.buffer              = source.buffer;
            copy.image               = image;
            copy.region.bufferOffset = source.offset;
            copy.region.subRange     = {0, 0, 1, AspectFlagBit::COLOR_BIT};
            copy.region.imageExtent  = {1, 1, 1};
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Copy(copy)));
        }
        const auto frozen = builder.Freeze();
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
        const auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(*graph)));
        EXPECT_TRUE(std::holds_alternative<FrameError>(context->Compile(inputs.lease, graph)));
    }
}

TEST_F(FrameGraphComposition, ImportedPreviousContentsDoNotPublishTheCurrentOutput)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    FrameGraphImage   imported;
    imported.descriptor.extent = {1, 1, 1};
    imported.descriptor.format = PixelFormat::RGBA8_UNORM;
    imported.descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
    imported.image             = ImagePtr(device->CreateImage(imported.descriptor));
    ASSERT_TRUE(imported.image);
    imported.initial = imported.final = ImageLayout::GENERAL;
    imported.initialized              = true;
    const auto created                = builder.Import(std::move(imported));
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(created));
    const auto       image = std::get<GraphImageHandle>(created);
    const ViewportId viewport{1, 1};
    composer.AddOutput({{viewport, 0, {1, 1}, PixelFormat::RGBA8_UNORM}, image, 1}, true);
    EXPECT_FALSE(composer.GetOutput(viewport)->exportRequested);
    EXPECT_FALSE(composer.ResolveViewOutput({viewport, 1}));
    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    EXPECT_TRUE(graph->GetData().images.front().initialized);
    EXPECT_TRUE(graph->GetData().imageExports.empty());
}

namespace {
    class PreparedRasterResolution : public FrameGraphComposition {
    protected:
        void SetUp() override
        {
            FrameGraphComposition::SetUp();
            if (!device || !context)
                return;
            const auto epoch = inputs.lease.context.deviceEpoch;
            meshKey          = {Uuid::CreateWithSeed(4201), 1, 1, epoch};
            materialKey      = {Uuid::CreateWithSeed(4202), 1, 1, epoch};
            imageKey         = {Uuid::CreateWithSeed(4203), 1, 1, epoch};
            Buffer::Descriptor descriptor;
            descriptor.size  = 16;
            descriptor.usage = BufferUsageFlagBit::VERTEX | BufferUsageFlagBit::INDEX;
            BufferPtr buffer(device->CreateBuffer(descriptor));
            ASSERT_TRUE(buffer);
            auto meshCpu          = std::make_shared<ResourceVersionData>();
            meshCpu->resource     = meshKey;
            auto materialCpu      = std::make_shared<ResourceVersionData>();
            materialCpu->resource = materialKey;
            catalog.pins          = {std::make_shared<ResourceVersionLease>(
                                ResourceVersionLease{meshCpu, std::make_shared<const ResourceBacking>(ResourceBufferBacking{buffer})}),
                                     std::make_shared<ResourceVersionLease>(
                                ResourceVersionLease{materialCpu, std::make_shared<const ResourceBacking>(ResourceBufferBacking{})})};
            meshes.push_back({meshKey, {{0, 12, 12}}, {{0, 0, 0, Format::F_RGB32, "POSITION", 0}}, {{12, 4, IndexType::U16, {1, 1, 0, 0, 0}}}});
            view.view.scene = {1, 1};
            PreparedDrawPacket packet;
            packet.entity.scene      = view.view.scene;
            packet.entity.entity     = {1, 1};
            packet.mesh.resource     = meshKey;
            packet.material.resource = materialKey;
            view.draws.push_back(packet);
        }
        void TearDown() override
        {
            builder.Reset();
            catalog.pins.clear();
            FrameGraphComposition::TearDown();
        }
        PreparedMaterialLayout Layout(bool declaresImage, bool activeImage, bool requiresPosition = false)
        {
            ShaderReflection reflection;
            reflection.kind         = ShaderReflectionKind::PROGRAM;
            reflection.complete     = true;
            reflection.stages       = ShaderStageFlagBit::FS;
            reflection.bindingModel = ShaderBindingModel::VULKAN_DESCRIPTORS;
            if (requiresPosition) {
                reflection.stages |= ShaderStageFlagBit::VS;
                reflection.vertexInputs = {{"POSITION", 0, 0, ShaderScalarType::FLOAT, 3}};
            }
            if (declaresImage) {
                ShaderResource image{"opacity", ShaderResourceType::SAMPLED_IMAGE, 2, 1, 1};
                image.texture           = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 4, false, false};
                image.stages            = ShaderStageFlagBit::FS;
                image.declarationOwner  = "test/prepared-raster";
                reflection.declarations = {image};
                if (activeImage) {
                    reflection.resources      = {image};
                    reflection.nativeBindings = {{2, 1, ShaderStageFlagBit::FS, 1, ShaderNativeCategory::DESCRIPTOR, 2, 1}};
                }
            }
            auto                  *shader = new CompositionShader(device, std::move(reflection));
            PreparedMaterialLayout layout;
            layout.resource   = materialKey;
            layout.shader     = ShaderPtr(shader);
            layout.vertexMask = RenderVertexMask(meshes.front().streams, meshes.front().attributes).mask;
            EXPECT_TRUE(shader->InitializeNames()) << shader->error;
            if (declaresImage) {
                layout.parameters.set = 2;
                layout.parameters.images.push_back({Name("opacity"), imageKey});
            }
            return layout;
        }
        std::variant<FrameError, PreparedRasterView>
        Resolve(const PreparedRasterIndex &index, Name tag = Name("opaque"), const ShaderVariant &pipeline = {})
        {
            return ResolvePreparedRaster(*device, *context, inputs.lease, builder, view.view.scene, view.draws, {}, index, tag, {}, pipeline);
        }
        RenderResourceKey               meshKey, materialKey, imageKey;
        FrozenResourceCatalog           catalog;
        std::vector<PreparedMeshLayout> meshes;
        PreparedViewData                view;
        FrameGraphBuilder               builder;
    };
} // namespace

TEST_F(PreparedRasterResolution, UnselectedTechniqueResourcesDoNotSuppressTheSelectedQueue)
{
    const std::array materials{
        PreparedMaterialTechniques{materialKey, {{Name("opaque"), Layout(false, false)}, {Name("shadow"), Layout(true, true)}}}};
    const auto indexed = BuildPreparedRasterIndex(catalog, meshes, materials);
    ASSERT_TRUE(std::holds_alternative<PreparedRasterIndex>(indexed));
    const auto &index = std::get<PreparedRasterIndex>(indexed);
    EXPECT_TRUE(index.GeometryReady(view.draws.front()));
    auto opaque = Resolve(index);
    ASSERT_TRUE(std::holds_alternative<PreparedRasterView>(opaque));
    EXPECT_EQ(std::get<PreparedRasterView>(opaque).draws.size(), 1u);
    for (const auto tag : {Name("shadow"), Name("other")}) {
        const auto omitted = Resolve(index, tag);
        ASSERT_TRUE(std::holds_alternative<PreparedRasterView>(omitted));
        EXPECT_TRUE(std::get<PreparedRasterView>(omitted).draws.empty());
    }
}

TEST_F(PreparedRasterResolution, InactiveImageParametersDoNotRequireBacking)
{
    const std::array materials{PreparedMaterialTechniques{materialKey, {{Name("opaque"), Layout(true, false)}}}};
    const auto       indexed = BuildPreparedRasterIndex(catalog, meshes, materials);
    ASSERT_TRUE(std::holds_alternative<PreparedRasterIndex>(indexed));
    const auto resolved = Resolve(std::get<PreparedRasterIndex>(indexed));
    ASSERT_TRUE(std::holds_alternative<PreparedRasterView>(resolved));
    EXPECT_EQ(std::get<PreparedRasterView>(resolved).draws.size(), 1u);
}

TEST_F(PreparedRasterResolution, UnavailableImagesDoNotHideInvalidVariantsAndResources)
{
    for (uint32_t fault = 0; fault < 6; ++fault) {
        SCOPED_TRACE(fault);
        auto       layout        = Layout(true, true);
        const auto originalCount = catalog.pins.size();
        if (fault == 0)
            layout.pipeline.entries.push_back({Name("SHADOWS"), 1});
        else if (fault == 1)
            ++layout.parameters.images.front().resource.deviceEpoch;
        else if (fault == 2)
            layout.parameters.images.front().name = Name("unknown");
        else if (fault >= 3) {
            auto cpu      = std::make_shared<ResourceVersionData>();
            cpu->resource = imageKey;
            if (fault == 3)
                catalog.pins.push_back(std::make_shared<ResourceVersionLease>(
                    ResourceVersionLease{cpu, std::make_shared<const ResourceBacking>(ResourceBufferBacking{})}));
            else {
                ResourceImageBacking backing;
                backing.descriptor.extent = {1, 1, 1};
                backing.descriptor.format = PixelFormat::RGBA8_UNORM;
                backing.descriptor.usage  = ImageUsageFlagBit::SAMPLED;
                backing.image             = fault == 4 ? ImagePtr(new Image()) : ImagePtr(device->CreateImage(backing.descriptor));
                ASSERT_TRUE(backing.image);
                if (fault == 5)
                    backing.descriptor.arrayLayers = 2;
                catalog.pins.push_back(
                    std::make_shared<ResourceVersionLease>(ResourceVersionLease{cpu, std::make_shared<const ResourceBacking>(backing)}));
            }
        }
        const std::array materials{PreparedMaterialTechniques{materialKey, {{Name("opaque"), std::move(layout)}}}};
        const auto       indexed = BuildPreparedRasterIndex(catalog, meshes, materials);
        ASSERT_TRUE(std::holds_alternative<PreparedRasterIndex>(indexed));
        EXPECT_TRUE(std::holds_alternative<FrameError>(Resolve(std::get<PreparedRasterIndex>(indexed))));
        catalog.pins.resize(originalCount);
    }
}

TEST_F(PreparedRasterResolution, UnavailableImagesDoNotHideInvalidVertexInputs)
{
    const auto attributes = meshes.front().attributes;
    for (const bool duplicate : {false, true}) {
        SCOPED_TRACE(duplicate);
        meshes.front().attributes = attributes;
        if (duplicate)
            meshes.front().attributes.push_back(attributes.front());
        else
            meshes.front().attributes.front().format = Format::F_RG32;
        const std::array materials{PreparedMaterialTechniques{materialKey, {{Name("opaque"), Layout(true, true, true)}}}};
        const auto       indexed = BuildPreparedRasterIndex(catalog, meshes, materials);
        ASSERT_TRUE(std::holds_alternative<PreparedRasterIndex>(indexed));
        const auto &index = std::get<PreparedRasterIndex>(indexed);
        EXPECT_FALSE(index.pins.contains(PreparedRasterIndex::Key(imageKey)));
        const auto resolved = Resolve(index);
        ASSERT_TRUE(std::holds_alternative<FrameError>(resolved));
        EXPECT_EQ(std::get<FrameError>(resolved).code, FrameErrorCode::INVALID_ARGUMENT);
        EXPECT_EQ(std::get<FrameError>(resolved).message,
                  duplicate ? "Mesh has duplicate shader input semantics" : "Mesh vertex format does not match the shader input type");
    }
}

TEST_F(PreparedRasterResolution, GraphLocalBuffersAndRepeatedViewsUseTheSameExactIndex)
{
    const std::array   materials{PreparedMaterialTechniques{materialKey, {{Name("opaque"), Layout(false, false)}}}};
    Buffer::Descriptor descriptor;
    descriptor.size  = 16;
    descriptor.usage = BufferUsageFlagBit::VERTEX | BufferUsageFlagBit::INDEX;
    const auto local = builder.CreateTransient(descriptor);
    ASSERT_TRUE(std::holds_alternative<GraphBufferHandle>(local));
    const auto       handle = std::get<GraphBufferHandle>(local);
    const std::array buffers{PreparedGraphBuffer{meshKey, handle}};
    const auto       indexed = BuildPreparedRasterIndex(catalog, meshes, materials, buffers);
    ASSERT_TRUE(std::holds_alternative<PreparedRasterIndex>(indexed));
    const auto &index = std::get<PreparedRasterIndex>(indexed);
    for (uint32_t i = 0; i < 2; ++i) {
        view.draws.front().world.v[12] = static_cast<float>(i);
        const auto resolved            = Resolve(index);
        ASSERT_TRUE(std::holds_alternative<PreparedRasterView>(resolved));
        const auto &draw = std::get<PreparedRasterView>(resolved).draws.front();
        EXPECT_EQ(draw.draw.vertices.front().range.buffer, handle);
        EXPECT_EQ(draw.world.v[12], static_cast<float>(i));
    }
    ++view.draws.front().material.resource.revision;
    EXPECT_FALSE(index.GeometryReady(view.draws.front()));
    EXPECT_TRUE(std::holds_alternative<FrameError>(Resolve(index)));
}

TEST_F(FrameGraphComposition, PersistentImageImportRetainsTrackingAlongsideOtherGraphOwners)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    Image::Descriptor descriptor;
    descriptor.format = PixelFormat::RGBA8_UNORM;
    descriptor.extent = {4, 4, 1};
    descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
    auto created      = composer.CreatePersistentImage(descriptor);
    ASSERT_TRUE(std::holds_alternative<FramePersistentImage>(created));
    auto       persistent = std::move(std::get<FramePersistentImage>(created));
    const auto imported   = composer.ImportPersistentImage(persistent);
    ASSERT_TRUE(std::holds_alternative<FrameImportedImage>(imported));
    EXPECT_FALSE(std::get<FrameImportedImage>(imported).initialized);
    const auto duplicate = composer.ImportPersistentImage(persistent);
    ASSERT_TRUE(std::holds_alternative<FrameImportedImage>(duplicate));
    EXPECT_EQ(std::get<FrameImportedImage>(duplicate).image, std::get<FrameImportedImage>(imported).image);

    auto                                owner         = std::make_shared<const uint32_t>(42u);
    const std::weak_ptr<const uint32_t> retainedOwner = owner;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.KeepAlive(owner)));
    auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    auto       graph       = std::move(std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto nativeImage = graph->GetData().images.front().image.GetOwned();
    persistent             = {};
    owner.reset();
    EXPECT_FALSE(retainedOwner.expired());
    EXPECT_EQ(context->PollCompleted({}), 0u);
    EXPECT_TRUE(std::holds_alternative<FrameResourceStateSnapshot>(context->GetResourceState(FrameResource{nativeImage})));
    EXPECT_FALSE(graph->GetData().images.front().initialized);
    EXPECT_EQ(graph->GetData().images.front().initial, ImageBoundaryState{ImageLayout::UNDEFINED});
    EXPECT_EQ(graph->GetData().images.front().final, ImageBoundaryState{ImageLayout::SHADER_READ_ONLY});
    graph.reset();
    EXPECT_TRUE(retainedOwner.expired());
    EXPECT_EQ(context->PollCompleted({}), 0u);
    EXPECT_TRUE(std::holds_alternative<FrameError>(context->GetResourceState(FrameResource{nativeImage})));
}

TEST_F(FrameGraphComposition, PersistentImageCreationAndImportRejectInvalidStorageAndOwners)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    Image::Descriptor descriptor;
    descriptor.format = PixelFormat::RGBA8_UNORM;
    descriptor.extent = {4, 4, 1};
    descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET;
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CreatePersistentImage(descriptor)));
    descriptor.usage |= ImageUsageFlagBit::SAMPLED;
    descriptor.extent.depth = 0;
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CreatePersistentImage(descriptor)));
    descriptor.extent.depth = 1;
    auto created            = composer.CreatePersistentImage(descriptor);
    ASSERT_TRUE(std::holds_alternative<FramePersistentImage>(created));
    auto                                persistent = std::move(std::get<FramePersistentImage>(created));
    std::unique_ptr<DeviceFrameContext> otherContext(device->CreateFrameContext({}));
    ASSERT_TRUE(otherContext);
    const auto begun = otherContext->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    FrameBuildInputs otherInputs;
    otherInputs.lease = std::get<DeviceFrameLease>(begun);
    FrameGraphBuilder otherBuilder;
    FrameComposer     other(*device, *otherContext, otherBuilder, otherInputs);
    const auto        wrongContext = other.ImportPersistentImage(persistent);
    ASSERT_TRUE(std::holds_alternative<FrameError>(wrongContext));
    EXPECT_EQ(std::get<FrameError>(wrongContext).code, FrameErrorCode::WRONG_CONTEXT);
    const auto moved = std::move(persistent);
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.ImportPersistentImage(persistent)));
    EXPECT_TRUE(std::holds_alternative<FrameImportedImage>(composer.ImportPersistentImage(moved)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.ImportPersistentImage({})));
}

TEST_F(FrameGraphComposition, ImageStatisticsValidateIdentityFormatExtentAndFreezeMetadata)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    Image::Descriptor descriptor;
    descriptor.extent  = {8, 4, 1};
    descriptor.format  = PixelFormat::RGBA8_UNORM;
    descriptor.usage   = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    const auto created = composer.CreateImage(descriptor);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(created));
    FrameImageStatisticsRequest request{std::get<GraphImageHandle>(created), Name("test.statistics"), {0, 1}, {8, 4}, {{Name("phase"), 2}}};
    auto                        wrong = request;
    ++wrong.image.graph;
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CollectImageStatistics(wrong)));
    wrong = request;
    ++wrong.extent.width;
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CollectImageStatistics(wrong)));
    wrong = request;
    wrong.values.resize(17);
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CollectImageStatistics(wrong)));
    descriptor.format = PixelFormat::RGBA8_SRGB;
    const auto srgb   = composer.CreateImage(descriptor);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(srgb));
    wrong       = request;
    wrong.image = std::get<GraphImageHandle>(srgb);
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CollectImageStatistics(wrong)));
    FrameRasterPass clear;
    clear.color = request.image;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Raster(std::move(clear))));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.CollectImageStatistics(request)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CollectImageStatistics(request)));
    request.values.front().value = 7;
    auto pending                 = composer.TakeImageStatistics();
    ASSERT_EQ(pending.size(), 1u);
    EXPECT_EQ(pending[0].statistics.values.front().value, 2u);
    EXPECT_EQ(pending[0].buffer->GetSize(), 8u * 4u * 4u);
    EXPECT_TRUE(composer.TakeImageStatistics().empty());
    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    ASSERT_EQ(graph->GetData().passes.size(), 2u);
    EXPECT_TRUE(std::get<BufferImageCopyPass>(graph->GetData().passes.back()).sideEffect);
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(*graph)));
}

TEST_F(FrameGraphComposition, ImageStatisticsBudgetRejectsOverflowBeforeAllocation)
{
    FrameGraphBuilder           builder;
    FrameComposer               composer(*device, *context, builder, inputs);
    FrameImageStatisticsRequest request{{}, Name("test.statistics"), {0, 1}, {UINT32_MAX, UINT32_MAX}};
    const auto                  result = composer.CollectImageStatistics(request);
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    EXPECT_EQ(std::get<FrameError>(result).code, FrameErrorCode::OUT_OF_MEMORY);
    EXPECT_EQ(builder.GetPassCount(), 0u);
    EXPECT_TRUE(composer.TakeImageStatistics().empty());
}

TEST_F(FrameGraphComposition, ImageStatisticsPassCapacityFailureLeavesNoImportedReadback)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    Image::Descriptor descriptor;
    descriptor.extent = {8, 4, 1};
    descriptor.format = PixelFormat::RGBA8_UNORM;
    descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
    auto created      = composer.CreateImage(descriptor);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(created));
    FrameImageStatisticsRequest request{std::get<GraphImageHandle>(created), Name("test.statistics"), {0, 1}, {8, 4}, {{Name("phase"), 3}}};
    FrameRasterPass             clear;
    clear.color = request.image;
    while (!builder.CheckPassCapacity())
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Raster(clear)));
    const auto passCount = builder.GetPassCount();
    ASSERT_GT(passCount, 0u);
    for (uint32_t retry = 0; retry < 4; ++retry) {
        const auto result = composer.CollectImageStatistics(request);
        ASSERT_TRUE(std::holds_alternative<FrameError>(result));
        EXPECT_EQ(std::get<FrameError>(result).code, FrameErrorCode::OUT_OF_MEMORY);
    }
    EXPECT_EQ(builder.GetPassCount(), passCount);
    EXPECT_TRUE(composer.TakeImageStatistics().empty());
    {
        const auto frozen = builder.Freeze();
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
        const auto &graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
        EXPECT_TRUE(graph->GetData().buffers.empty());
        EXPECT_EQ(graph->GetData().passes.size(), passCount);
        const auto sealed = composer.CollectImageStatistics(request);
        ASSERT_TRUE(std::holds_alternative<FrameError>(sealed));
        EXPECT_EQ(std::get<FrameError>(sealed).code, FrameErrorCode::INVALID_STATE);
        EXPECT_TRUE(graph->GetData().buffers.empty());
    }
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Reset()));
    created = composer.CreateImage(descriptor);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(created));
    request.image = std::get<GraphImageHandle>(created);
    clear.color   = request.image;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Raster(clear)));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.CollectImageStatistics(request)));
    const auto pending = composer.TakeImageStatistics();
    ASSERT_EQ(pending.size(), 1u);
    EXPECT_EQ(pending.front().statistics.values.front().value, 3u);
    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    EXPECT_EQ(graph->GetData().buffers.size(), 1u);
    EXPECT_EQ(graph->GetData().passes.size(), 2u);
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(*graph)));
}

TEST_F(FrameGraphComposition, SamplerCacheDeduplicatesAndInvalidatesAcrossDeviceEpochs)
{
    FrameSamplerCache cache;
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs, &cache);
    Sampler::Descriptor linear;
    linear.minFilter = Filter::LINEAR;
    linear.magFilter = Filter::LINEAR;
    Sampler::Descriptor nearest;
    nearest.minFilter = Filter::NEAREST;
    nearest.magFilter = Filter::NEAREST;

    auto s1 = composer.CreateSampler(linear);
    auto s2 = composer.CreateSampler(linear);
    auto s3 = composer.CreateSampler(nearest);
    ASSERT_TRUE(std::holds_alternative<SamplerPtr>(s1));
    ASSERT_TRUE(std::holds_alternative<SamplerPtr>(s2));
    ASSERT_TRUE(std::holds_alternative<SamplerPtr>(s3));
    EXPECT_EQ(std::get<SamplerPtr>(s1).Get(), std::get<SamplerPtr>(s2).Get());
    EXPECT_NE(std::get<SamplerPtr>(s1).Get(), std::get<SamplerPtr>(s3).Get());

    auto nextInputs = inputs;
    ++nextInputs.lease.context.deviceEpoch;
    FrameComposer nextComposer(*device, *context, builder, nextInputs, &cache);
    auto          s4 = nextComposer.CreateSampler(linear);
    ASSERT_TRUE(std::holds_alternative<SamplerPtr>(s4));
    EXPECT_NE(std::get<SamplerPtr>(s4).Get(), std::get<SamplerPtr>(s1).Get());

    // Fill past the 1024-entry LRU cap and verify newly inserted descriptors still cache instead of freezing.
    for (uint32_t i = 0; i < 1030; ++i) {
        Sampler::Descriptor varied = linear;
        varied.minLod              = static_cast<float>(i);
        ASSERT_TRUE(std::holds_alternative<SamplerPtr>(nextComposer.CreateSampler(varied)));
    }
    Sampler::Descriptor fresh = linear;
    fresh.minLod              = 5000.f;
    auto fresh1               = nextComposer.CreateSampler(fresh);
    auto fresh2               = nextComposer.CreateSampler(fresh);
    ASSERT_TRUE(std::holds_alternative<SamplerPtr>(fresh1));
    ASSERT_TRUE(std::holds_alternative<SamplerPtr>(fresh2));
    EXPECT_EQ(std::get<SamplerPtr>(fresh1).Get(), std::get<SamplerPtr>(fresh2).Get());
}

TEST_F(FrameGraphComposition, SharedLinearUploadCoalescesOver300UploadsAndPreservesStorageAlignment)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    const uint64_t    storageAlign = std::max<uint64_t>(64u, device->GetCapability().minStorageBufferOffsetAlignment);
    std::array<std::byte, 48> smallPayload{};
    std::vector<RasterBufferRange> ranges;
    ranges.reserve(320);
    for (uint32_t i = 0; i < 320; ++i) {
        const BufferUsageFlags usage = (i % 4 == 0)   ? BufferUsageFlagBit::STORAGE
                                       : (i % 4 == 1) ? BufferUsageFlagBit::VERTEX
                                       : (i % 4 == 2) ? BufferUsageFlagBit::INDEX
                                                      : (BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_SRC);
        const uint64_t         reqAlign = (i % 8 == 0) ? 128u : 0u;
        auto                   uploaded = composer.Upload(smallPayload, usage, reqAlign);
        ASSERT_TRUE(std::holds_alternative<RasterBufferRange>(uploaded)) << i;
        const auto range = std::get<RasterBufferRange>(uploaded);
        EXPECT_EQ(range.size, smallPayload.size());
        if (usage.TestBit(BufferUsageFlagBit::STORAGE))
            EXPECT_EQ(range.offset % storageAlign, 0u) << i;
        else
            EXPECT_EQ(range.offset % 16u, 0u) << i;
        if (reqAlign)
            EXPECT_EQ(range.offset % reqAlign, 0u) << i;
        ranges.push_back(range);
        if (i == 160) {
            // Interleaved non-copy pass breaks tail copy coalescing cleanly without corrupting subsequent slices.
            Image::Descriptor desc;
            desc.format = PixelFormat::RGBA8_UNORM;
            desc.extent = {4, 4, 1};
            desc.usage  = ImageUsageFlagBit::RENDER_TARGET;
            auto img    = composer.CreateImage(desc);
            ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(img));
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
                composer.ClearImage(ClearImagePass{.image = std::get<GraphImageHandle>(img), .sideEffect = true})));
        }
    }
    // Verify copy-from-upload (TRANSFER_SRC) works and exports cleanly.
    Buffer::Descriptor dstDesc{smallPayload.size(), BufferUsageFlagBit::TRANSFER_DST | BufferUsageFlagBit::TRANSFER_SRC, MemoryType::GPU_ONLY};
    auto               dst = composer.CreateBuffer(dstDesc);
    ASSERT_TRUE(std::holds_alternative<GraphBufferHandle>(dst));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
        composer.Copy(BufferCopyPass{ranges.back().buffer, std::get<GraphBufferHandle>(dst), ranges.back().offset, 0, smallPayload.size()})));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Export(GraphBufferExport{std::get<GraphBufferHandle>(dst), 0, smallPayload.size()})));

    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &graph = *std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    // 320 uploads must share very few transient buffers and coalesced copies instead of 320 buffers / 320 copies.
    EXPECT_LE(graph.GetData().buffers.size(), 8u);
    EXPECT_LE(graph.GetData().passes.size(), 16u);
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(graph)));
}

TEST_F(FrameGraphComposition, ImportPersistentImageHonorsCustomFinalLayoutAndRejectsInvalid)
{
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs);
    Image::Descriptor desc;
    desc.format = PixelFormat::RGBA8_UNORM;
    desc.extent = {4, 4, 1};
    desc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::TRANSFER_SRC;
    auto created = composer.CreatePersistentImage(desc);
    ASSERT_TRUE(std::holds_alternative<FramePersistentImage>(created));
    const auto &persistent = std::get<FramePersistentImage>(created);
    auto        rejected   = composer.ImportPersistentImage(persistent, ImageLayout::END);
    ASSERT_TRUE(std::holds_alternative<FrameError>(rejected));
    EXPECT_EQ(std::get<FrameError>(rejected).code, FrameErrorCode::INVALID_ARGUMENT);
    auto imported = composer.ImportPersistentImage(persistent, ImageLayout::TRANSFER_SRC);
    ASSERT_TRUE(std::holds_alternative<FrameImportedImage>(imported));
    const auto handle = std::get<FrameImportedImage>(imported).image;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.ClearImage(ClearImagePass{.image = handle})));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Export(handle)));
    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &graph = *std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    ASSERT_EQ(graph.GetData().images.size(), 1u);
    EXPECT_EQ(graph.GetData().images[0].final.At(0), ImageLayout::TRANSFER_SRC);
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(graph)));
}

TEST_F(FrameGraphComposition, ShaderCacheDeduplicatesAndDistinguishesStageReflectionAndMetadata)
{
    ShaderReflection stageRefl;
    stageRefl.threadGroupSize[0] = stageRefl.threadGroupSize[1] = stageRefl.threadGroupSize[2] = 1u;
    ShaderStageArtifactPtr stage;
    if (device->GetAPI() == API::METAL) {
        constexpr std::string_view msl = "#include <metal_stdlib>\nusing namespace metal;\nkernel void main() {}\n";
        std::vector<uint8_t>       mslBytes(msl.size());
        std::memcpy(mslBytes.data(), msl.data(), msl.size());
        stage = test::MakeTestShaderArtifact(ShaderTarget::MSL, ShaderStageFlagBit::CS, mslBytes, "main", stageRefl, "test/cache-cs.metal");
    } else {
        constexpr uint32_t spirv[] = {
            0x07230203, 0x00010500, 0x00000000, 0x00000005, 0x00000000, 0x00020011, 0x00000001, 0x0003000E, 0x00000000,
            0x00000001, 0x0005000F, 0x00000005, 0x00000001, 0x6E69616D, 0x00000000, 0x00060010, 0x00000001, 0x00000011,
            0x00000001, 0x00000001, 0x00000001, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00050036,
            0x00000002, 0x00000001, 0x00000000, 0x00000003, 0x000200F8, 0x00000004, 0x000100FD, 0x00010038,
        };
        std::vector<uint8_t> spirvBytes(sizeof(spirv));
        std::memcpy(spirvBytes.data(), spirv, sizeof(spirv));
        stage = test::MakeTestShaderArtifact(ShaderTarget::SPIRV, ShaderStageFlagBit::CS, spirvBytes, "main", stageRefl, "test/cache-cs.slang");
    }
    ASSERT_TRUE(stage);

    // Keep a mutable alias to verify FrameShaderCache snapshots stages instead of aliasing caller storage.
    auto mutableStage = std::make_shared<ShaderStageArtifact>(*stage);
    RenderTechniqueData tech;
    tech.backend = device->GetAPI();
    tech.compute = mutableStage;
    std::string mergeError;
    ASSERT_TRUE(MergeShaderReflections(stage->reflection, tech.reflection, mergeError)) << mergeError;

    FrameShaderCache  shaderCache;
    FrameGraphBuilder builder;
    FrameComposer     composer(*device, *context, builder, inputs, nullptr, &shaderCache);

    const auto s1 = composer.CreateShader(tech);
    const auto s2 = composer.CreateShader(tech);
    ASSERT_TRUE(std::holds_alternative<ShaderPtr>(s1));
    ASSERT_TRUE(std::holds_alternative<ShaderPtr>(s2));
    EXPECT_EQ(std::get<ShaderPtr>(s1).Get(), std::get<ShaderPtr>(s2).Get());

    // Mutating the caller-owned stage in place must miss cache and fail validation.
    mutableStage->reflection.threadGroupSize[0] = 2u;
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CreateShader(tech)));
    mutableStage->reflection.threadGroupSize[0] = 1u;

    // Unsealed stage (artifactId == 0) must not collide with the cached sealed shader.
    auto unsealedStage        = std::make_shared<ShaderStageArtifact>(*stage);
    unsealedStage->artifactId = 0;
    auto unsealedTech         = tech;
    unsealedTech.compute      = unsealedStage;
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CreateShader(unsealedTech)));

    // Differing specialization entries must miss cache rather than returning the unspecialized shader.
    auto specialized = tech;
    specialized.specialization.entries.push_back({1u, 1u, ShaderStageFlagBit::CS, ShaderVariantType::BOOL, "SPEC_FLAG"});
    EXPECT_TRUE(std::holds_alternative<FrameError>(composer.CreateShader(specialized)));
}

TEST_F(FrameGraphComposition, UploadLargeAlignmentSkipsBadCoalescingAndRejectsUnsupportedUsage)
{
    FrameGraphBuilder         builder;
    FrameComposer             composer(*device, *context, builder, inputs);
    std::array<std::byte, 48> firstBytes{};
    std::array<std::byte, 64> secondBytes{};
    firstBytes.fill(std::byte{0x11});
    secondBytes.fill(std::byte{0x22});

    // Unsupported extra usage bits (e.g. INDIRECT) must be rejected instead of silently dropped.
    const auto badUsage = composer.Upload(firstBytes, BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::INDIRECT);
    ASSERT_TRUE(std::holds_alternative<FrameError>(badUsage));
    EXPECT_EQ(std::get<FrameError>(badUsage).code, FrameErrorCode::INVALID_ARGUMENT);

    // 48B upload followed by 8192B-aligned upload (pad=8144 > 4096) must emit a separate copy at dstOffset=8192.
    const auto r1 = composer.Upload(firstBytes, BufferUsageFlagBit::VERTEX);
    const auto r2 = composer.Upload(secondBytes, BufferUsageFlagBit::STORAGE, 8192u);
    ASSERT_TRUE(std::holds_alternative<RasterBufferRange>(r1));
    ASSERT_TRUE(std::holds_alternative<RasterBufferRange>(r2));
    const auto range1 = std::get<RasterBufferRange>(r1);
    const auto range2 = std::get<RasterBufferRange>(r2);
    EXPECT_EQ(range1.buffer, range2.buffer);
    EXPECT_EQ(range1.offset, 0u);
    EXPECT_EQ(range2.offset, 8192u);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(composer.Export(GraphBufferExport{range2.buffer, range2.offset, range2.size})));

    const auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &graph = *std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    ASSERT_EQ(graph.GetData().passes.size(), 2u);
    const auto &copy1 = std::get<BufferCopyPass>(graph.GetData().passes[0]);
    const auto &copy2 = std::get<BufferCopyPass>(graph.GetData().passes[1]);
    EXPECT_EQ(copy1.destinationOffset, 0u);
    EXPECT_EQ(copy1.size, firstBytes.size());
    EXPECT_EQ(copy2.destinationOffset, 8192u);
    EXPECT_EQ(copy2.size, secondBytes.size());
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(graph)));
}

TEST_F(FrameGraphComposition, WriteUniformAndUploadRejectFrozenBuilderAndInvalidateOnReset)
{
    DeviceFrameContextInitInfo twoSlotInfo;
    twoSlotInfo.allocations.uniformBytes = device->GetCapability().minUniformBufferOffsetAlignment * 2;
    std::unique_ptr<DeviceFrameContext> twoSlotCtx(device->CreateFrameContext(twoSlotInfo));
    ASSERT_TRUE(twoSlotCtx);
    const auto begun = twoSlotCtx->TryBeginSlot();
    ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begun));
    FrameBuildInputs twoSlotInputs;
    twoSlotInputs.lease = std::get<DeviceFrameLease>(begun);

    FrameGraphBuilder         builder;
    FrameComposer             composer(*device, *twoSlotCtx, builder, twoSlotInputs);
    std::array<std::byte, 16> payload{};
    payload.fill(std::byte{0x5A});

    const auto u1 = composer.WriteUniform(0, 0, payload, ShaderResourceType::UNIFORM_BUFFER_DYNAMIC);
    ASSERT_TRUE(std::holds_alternative<RasterUniformBinding>(u1));
    const auto firstGraphId = std::get<RasterUniformBinding>(u1).range.buffer.graph;
    EXPECT_EQ(firstGraphId, builder.GetId());

    {
        const auto frozen = builder.Freeze();
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
        const auto uFrozen = composer.WriteUniform(0, 0, payload, ShaderResourceType::UNIFORM_BUFFER_DYNAMIC);
        ASSERT_TRUE(std::holds_alternative<FrameError>(uFrozen));
        EXPECT_EQ(std::get<FrameError>(uFrozen).code, FrameErrorCode::INVALID_STATE);
        const auto upFrozen = composer.Upload(payload, BufferUsageFlagBit::VERTEX);
        ASSERT_TRUE(std::holds_alternative<FrameError>(upFrozen));
        EXPECT_EQ(std::get<FrameError>(upFrozen).code, FrameErrorCode::INVALID_STATE);
    }

    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Reset()));
    const auto u2 = composer.WriteUniform(0, 0, payload, ShaderResourceType::UNIFORM_BUFFER_DYNAMIC);
    ASSERT_TRUE(std::holds_alternative<RasterUniformBinding>(u2));
    EXPECT_NE(std::get<RasterUniformBinding>(u2).range.buffer.graph, firstGraphId);
    EXPECT_EQ(std::get<RasterUniformBinding>(u2).range.buffer.graph, builder.GetId());

    const auto up2 = composer.Upload(payload, BufferUsageFlagBit::VERTEX);
    ASSERT_TRUE(std::holds_alternative<RasterBufferRange>(up2));
    EXPECT_EQ(std::get<RasterBufferRange>(up2).buffer.graph, builder.GetId());
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
        composer.Export(GraphBufferExport{std::get<RasterBufferRange>(up2).buffer, 0, payload.size()})));
    const auto frozen2 = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen2));
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(*std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen2))));
}

TEST_F(PreparedRasterResolution, DuplicateVariantKeysFailSymmetricallyAndDrawsReuseImportedBuffer)
{
    // Equal-size duplicate variant keys must be rejected by SameVariant on both sides.
    auto dupLayout = Layout(false, false);
    dupLayout.pipeline.entries = {{Name("A"), 1}, {Name("A"), 1}};
    const std::array dupLayouts{dupLayout};
    ShaderVariant    dupQuery;
    dupQuery.entries = {{Name("A"), 1}, {Name("A"), 1}};
    EXPECT_EQ(FindMaterialVariant(dupLayouts, materialKey, false, dupQuery, dupLayout.vertexMask), nullptr);

    auto validTwo = Layout(false, false);
    validTwo.pipeline.entries = {{Name("A"), 1}, {Name("B"), 2}};
    const std::array validLayouts{validTwo};
    EXPECT_EQ(FindMaterialVariant(validLayouts, materialKey, false, dupQuery, validTwo.vertexMask), nullptr);
    ShaderVariant cleanTwo;
    cleanTwo.entries = {{Name("B"), 2}, {Name("A"), 1}};
    EXPECT_EQ(FindMaterialVariant(dupLayouts, materialKey, false, cleanTwo, dupLayout.vertexMask), nullptr);
    EXPECT_NE(FindMaterialVariant(validLayouts, materialKey, false, cleanTwo, validTwo.vertexMask), nullptr);

    // 10 distinct (mesh, material) combos + 10 repeated draws exercise the hash-backed combo lookup and buffer import dedup.
    std::vector<PreparedMaterialTechniques> materials;
    view.draws.clear();
    const auto epoch = inputs.lease.context.deviceEpoch;
    for (uint32_t i = 0; i < 10; ++i) {
        const RenderResourceKey matKey{Uuid::CreateWithSeed(4300 + i), 1, 1, epoch};
        auto                    matCpu = std::make_shared<ResourceVersionData>();
        matCpu->resource               = matKey;
        catalog.pins.push_back(std::make_shared<ResourceVersionLease>(
            ResourceVersionLease{matCpu, std::make_shared<const ResourceBacking>(ResourceBufferBacking{})}));
        auto layout     = Layout(false, false);
        layout.resource = matKey;
        materials.push_back(PreparedMaterialTechniques{matKey, {{Name("opaque"), std::move(layout)}}});

        for (uint32_t rep = 0; rep < 2; ++rep) {
            PreparedDrawPacket pkt;
            pkt.entity.scene      = view.view.scene;
            pkt.entity.entity     = {i * 2 + rep + 1, 1};
            pkt.mesh.resource     = meshKey;
            pkt.material.resource = matKey;
            view.draws.push_back(pkt);
        }
    }
    const auto indexed = BuildPreparedRasterIndex(catalog, meshes, materials);
    ASSERT_TRUE(std::holds_alternative<PreparedRasterIndex>(indexed));
    const auto resolved = Resolve(std::get<PreparedRasterIndex>(indexed));
    ASSERT_TRUE(std::holds_alternative<PreparedRasterView>(resolved));
    const auto &draws = std::get<PreparedRasterView>(resolved).draws;
    ASSERT_EQ(draws.size(), 20u);
    const auto sharedBuffer = draws.front().draw.vertices.front().range.buffer;
    for (const auto &d : draws) {
        EXPECT_EQ(d.draw.vertices.front().range.buffer, sharedBuffer);
    }
}
