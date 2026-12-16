//
// Created on 2026/11/26.
//

#include "MaterialBlock.h"
#include "OpaquePass.h"
#include "SceneBatch.h"
#include "ShaderSourcesFixture.h"
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/IRenderFeature.h>
#include <aurora/renderer/RenderCommands.h>
#include <cstring>
#include <gtest/gtest.h>
#include <variant>

using namespace sky;
using namespace sky::aurora;

TEST(ScenePassRegistrationTest, InvalidIdAndQualityPreserveExistingCommands)
{
    FramePacket packet;
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{7, 1}, false});

    const auto invalidId = RegisterScenePass(packet, {});
    ASSERT_TRUE(invalidId);
    EXPECT_EQ(invalidId->code, RendererErrorCode::INVALID_ARGUMENT);
    ASSERT_EQ(packet.featureCommands.size(), 1u);

    SceneEnvironmentQuality quality;
    quality.medium.resolutionDivisor = 0;
    const auto invalidQuality        = RegisterScenePass(packet, {3, 1}, {}, {}, quality);
    ASSERT_TRUE(invalidQuality);
    EXPECT_EQ(invalidQuality->code, RendererErrorCode::INVALID_ARGUMENT);
    ASSERT_EQ(packet.featureCommands.size(), 1u);
    const auto *existing = std::get_if<SetRenderFeatureEnabled>(&packet.featureCommands.front());
    ASSERT_NE(existing, nullptr);
    EXPECT_EQ(existing->id, (RenderFeatureId{7, 1}));
    EXPECT_FALSE(existing->enabled);
}

TEST(ScenePassRegistrationTest, BothOverloadsAppendOwnedSceneFeature)
{
    for (const bool explicitQuality : {false, true}) {
        SCOPED_TRACE(explicitQuality ? "explicit quality" : "default quality");
        FramePacket packet;
        packet.featureCommands.push_back(SetRenderFeatureEnabled{{7, 1}, false});
        SceneEnvironmentQuality quality;
        quality.medium.resolutionDivisor = 2;
        const RenderFeatureId id{3, 1};
        const auto            error = explicitQuality ? RegisterScenePass(packet, id, {}, {}, quality) : RegisterScenePass(packet, id);
        ASSERT_FALSE(error);
        ASSERT_EQ(packet.featureCommands.size(), 2u);
        const auto *existing = std::get_if<SetRenderFeatureEnabled>(&packet.featureCommands.front());
        ASSERT_NE(existing, nullptr);
        EXPECT_EQ(existing->id, (RenderFeatureId{7, 1}));
        EXPECT_FALSE(existing->enabled);
        const auto *registration = std::get_if<RegisterRenderFeature>(&packet.featureCommands.back());
        ASSERT_NE(registration, nullptr);
        EXPECT_EQ(registration->id, id);
        EXPECT_EQ(registration->name, Name("aurora.scene"));
        ASSERT_NE(registration->feature, nullptr);
        EXPECT_EQ(registration->feature->GetName(), registration->name);
    }
}

namespace {
    class MaterialCacheTestShader final : public Shader {
    public:
        bool Init(std::string &error, bool includeMaterial)
        {
            reflection.kind         = ShaderReflectionKind::PROGRAM;
            reflection.bindingModel = ShaderBindingModel::VULKAN_DESCRIPTORS;
            reflection.complete     = true;
            reflection.stages       = ShaderStageFlagBit::VS | ShaderStageFlagBit::FS;

            for (const auto *schema : {&shared::GetOpaquePassReflection(), &shared::GetSceneBatchReflection()}) {
                for (const auto &res : schema->resources)
                    reflection.resources.push_back(res);
                for (const auto &blk : schema->blocks)
                    reflection.blocks.push_back(blk);
            }

            if (includeMaterial) {
                constexpr uint32_t kMatSet = shared::MaterialBlockBindings::gMaterial.set;
                ShaderResource     matRes{"gMaterial", ShaderResourceType::UNIFORM_BUFFER_DYNAMIC, kMatSet, 0, 1};
                matRes.stages           = ShaderStageFlagBit::FS;
                matRes.declarationOwner = "test/mat-cache";
                reflection.resources.push_back(matRes);

                ShaderBlockMember uvMat;
                uvMat.name         = "uvTransform";
                uvMat.offset       = 0;
                uvMat.size         = 64;
                uvMat.scalarType   = ShaderScalarType::FLOAT;
                uvMat.kind         = ShaderTypeKind::MATRIX;
                uvMat.rows         = 4;
                uvMat.cols         = 4;
                uvMat.alignment    = 16;
                uvMat.scalarBytes  = 4;
                uvMat.matrixStride = 16;
                uvMat.matrixLayout = ShaderMatrixLayout::COLUMN_MAJOR;
                reflection.blocks.push_back({"gMaterial", "MatParams", kMatSet, 0, 64, {uvMat}, 16});
            }

            for (auto &res : reflection.resources) {
                res.stages           = ShaderStageFlagBit::FS;
                res.declarationOwner = "test/mat-cache";
                reflection.nativeBindings.push_back({res.set, res.binding, ShaderStageFlagBit::FS, res.binding,
                                                     ShaderNativeCategory::DESCRIPTOR, res.set, res.count});
            }
            reflection.declarations   = reflection.resources;
            reflection.declaredBlocks = reflection.blocks;
            return BuildShaderParameterTable(reflection, 1, {}, parameters, error);
        }
        const ShaderReflection &GetReflection() const override
        {
            return reflection;
        }
        ShaderReflection reflection;
    };

    class MaterialCacheSceneContext final : public FrameGraphBuildContext, public FrameFeaturePrepareContext {
    public:
        MaterialCacheSceneContext()
        {
            inputs.prepared = frame;
            inputs.lease    = {{API::VULKAN, 1, 1}, 0, 1};
            target.output   = {{0, 1}, 1, {64, 64}, PixelFormat::RGBA8_UNORM};
            target.color    = {1, 0};
        }
        RendererInfo GetRendererInfo() const override
        {
            return {API::VULKAN, 1, 1};
        }
        const FrameBuildInputs &GetInputs() const override
        {
            return inputs;
        }
        std::optional<FrameRenderTarget> GetOutput(ViewportId id) const override
        {
            return id == target.output.viewport ? std::optional{target} : std::nullopt;
        }
        std::optional<GraphImageHandle> ResolveViewOutput(ViewOutputRef) const override
        {
            return {};
        }
        std::optional<GraphImageHandle> ResolveImage(const RenderResourceKey &) const override
        {
            return {};
        }
        std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        std::variant<FrameError, SamplerPtr> CreateSampler(const Sampler::Descriptor &) override
        {
            return SamplerPtr(new Sampler);
        }
        std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte> bytes, BufferUsageFlags, uint64_t = 0) override
        {
            return RasterBufferRange{{1, nextHandle++}, 0, bytes.size()};
        }
        std::variant<FrameError, RasterUniformBinding>
        WriteUniform(uint32_t set, uint32_t binding, std::span<const std::byte> bytes, ShaderResourceType) override
        {
            if (set == shared::MaterialBlockBindings::gMaterial.set)
                materialWrites.emplace_back(bytes.begin(), bytes.end());
            return RasterUniformBinding{set, binding, {{1, nextHandle++}, 0, bytes.size()}, 0};
        }
        std::variant<FrameError, std::vector<ResolvedRasterDraw>>
        ResolveDraws(Name tag, Rect2D, PreparedDrawList, const ShaderVariant *) override
        {
            if (tag == Name("opaque"))
                return opaqueDraws;
            return std::vector<ResolvedRasterDraw>{};
        }
        std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &) override
        {
            return GraphBufferHandle{1, nextHandle++};
        }
        std::variant<FrameError, GraphImageHandle> CreateImage(const Image::Descriptor &) override
        {
            return GraphImageHandle{1, nextHandle++};
        }
        FrameOperationResult Copy(BufferCopyPass) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult Copy(BufferImageCopyPass) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult Raster(FrameRasterPass pass) override
        {
            passes.push_back(std::move(pass));
            return FrameOperationComplete{};
        }
        FrameOperationResult Compute(FrameComputePass) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult Custom(FrameCustomPass) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult ClearImage(ClearImagePass) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult Export(GraphBufferExport) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult Export(GraphImageHandle) override
        {
            return FrameOperationComplete{};
        }
        std::shared_ptr<PreparedFrame>      frame = std::make_shared<PreparedFrame>();
        FrameBuildInputs                    inputs;
        FrameRenderTarget                   target;
        std::vector<ResolvedRasterDraw>     opaqueDraws;
        std::vector<std::vector<std::byte>> materialWrites;
        std::vector<FrameRasterPass>        passes;
        uint32_t                            nextHandle = 1;
    };
} // namespace

TEST(ScenePassRegistrationTest, SceneRenderFeatureMaterialCacheGuardsEmptySetAndMatrixLayout)
{
    auto       *noMatShaderRaw = new MaterialCacheTestShader;
    ShaderPtr   noMatShader(noMatShaderRaw);
    auto       *matShaderRaw = new MaterialCacheTestShader;
    ShaderPtr   matShader(matShaderRaw);
    std::string error;
    ASSERT_TRUE(noMatShaderRaw->Init(error, false)) << error;
    ASSERT_TRUE(matShaderRaw->Init(error, true)) << error;

    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    ShaderResources resources;
    resources.mode    = ShaderResourceMode::DEVELOPMENT;
    resources.sources = std::shared_ptr<ShaderFileSystem>(&files, [](ShaderFileSystem *) {});

    auto                      feature = CreateSceneRenderFeature(Name("aurora.scene"), resources);
    MaterialCacheSceneContext ctx;
    const auto                prepared = feature->Prepare(ctx);
    if (const auto *err = std::get_if<FrameError>(&prepared))
        ADD_FAILURE() << err->message;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(prepared));

    // Asymmetric 4x4 matrix so column-major vs row-major packing produces distinct UBO bytes.
    Matrix4 mat = RenderIdentityMatrix();
    mat.v[1]    = 2.0f;
    mat.v[4]    = 7.0f;
    ShaderDataValue colMajor = MakeShaderData(mat);
    colMajor.matrixLayout    = ShaderMatrixLayout::COLUMN_MAJOR;
    ShaderDataValue rowMajor = MakeShaderData(mat);
    rowMajor.matrixLayout    = ShaderMatrixLayout::ROW_MAJOR;
    ASSERT_EQ(colMajor.bytes, rowMajor.bytes);

    auto makeDraw = [](uint32_t entityIdx, ShaderPtr s, RenderMaterialParameters params) {
        ResolvedRasterDraw d;
        d.entity       = {{0, 1}, {entityIdx, 1}};
        d.draw.shader  = std::move(s);
        d.draw.command = {3, 1, 0, 0};
        d.material     = std::move(params);
        return d;
    };

    RenderMaterialParameters emptySetZero;
    emptySetZero.set = 0;
    RenderMaterialParameters emptySetOob;
    emptySetOob.set = 4;

    RenderMaterialParameters colParams;
    colParams.set    = shared::MaterialBlockBindings::gMaterial.set;
    colParams.values = {{Name("gMaterial.uvTransform"), colMajor}};

    RenderMaterialParameters rowParams;
    rowParams.set    = shared::MaterialBlockBindings::gMaterial.set;
    rowParams.values = {{Name("gMaterial.uvTransform"), rowMajor}};

    // Draws 0-1 check set=0/4 bounds; draws 2-3 check matrixLayout cache key; draw 4 reuses draw 2.
    ctx.opaqueDraws = {
        makeDraw(1, noMatShader, emptySetZero),
        makeDraw(2, noMatShader, emptySetOob),
        makeDraw(3, matShader, colParams),
        makeDraw(4, matShader, rowParams),
        makeDraw(5, matShader, colParams),
    };

    PreparedViewData view;
    view.id          = {0, 1};
    view.view.scene  = {0, 1};
    view.view.output = ctx.target.output.viewport;
    const auto built = feature->BuildView(ctx, view);
    if (const auto *err = std::get_if<FrameError>(&built))
        ADD_FAILURE() << err->message;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(built));
    ASSERT_EQ(ctx.passes.size(), 1u);
    ASSERT_EQ(ctx.passes.front().draws.size(), 5u);
    // Draws 0 & 1 have no Set 2 resources; draws 2 & 3 pack distinct col-major vs row-major UBOs;
    // draw 4 reuses draw 2's hoisted Set 2 binding without a 3rd material UBO write.
    ASSERT_EQ(ctx.materialWrites.size(), 2u);
    EXPECT_NE(ctx.materialWrites[0], ctx.materialWrites[1]);

    // OnEnabledChanged clears both schema and material binding caches; subsequent BuildView still succeeds.
    feature->OnEnabledChanged(false);
    feature->OnEnabledChanged(true);
    ctx.materialWrites.clear();
    ctx.passes.clear();
    const auto rebuilt = feature->BuildView(ctx, view);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(rebuilt));
    ASSERT_EQ(ctx.materialWrites.size(), 2u);
    EXPECT_NE(ctx.materialWrites[0], ctx.materialWrites[1]);
}
