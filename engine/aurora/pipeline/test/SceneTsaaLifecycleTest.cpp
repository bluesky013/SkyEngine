//
// Created on 2026/12/06.
//

#include "MotionBatch.h"
#include "MotionPass.h"
#include "PreviousSkin.h"
#include "SceneBatch.h"
#include "SceneTsaaRenderer.h"
#include "ShaderArtifactTest.h"
#include "ShaderSourcesFixture.h"
#include "SkinningBatch.h"
#include <algorithm>
#include <cstring>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <string_view>

using namespace sky;
using namespace sky::aurora;

namespace {
    class TsaaLifecycleShader final : public Shader {
    public:
        bool Init(std::string &error, ShaderReflection schema = shared::GetTsaaPassReflection())
        {
            reflection              = std::move(schema);
            reflection.kind         = ShaderReflectionKind::PROGRAM;
            reflection.bindingModel = ShaderBindingModel::VULKAN_DESCRIPTORS;
            reflection.complete     = true;
            reflection.stages       = ShaderStageFlagBit::FS;
            for (auto &resource : reflection.resources) {
                resource.stages           = ShaderStageFlagBit::FS;
                resource.declarationOwner = "test/tsaa-lifecycle";
                reflection.nativeBindings.push_back({resource.set, resource.binding, ShaderStageFlagBit::FS, resource.binding,
                                                     ShaderNativeCategory::DESCRIPTOR, resource.set, resource.count});
            }
            reflection.declarations   = reflection.resources;
            reflection.declaredBlocks = reflection.blocks;
            return BuildShaderParameterTable(reflection, 1, {}, parameters, error);
        }
        const ShaderReflection &GetReflection() const override
        {
            return reflection;
        }

    private:
        ShaderReflection reflection;
    };

    class TsaaLifecycleContext final : public FrameGraphBuildContext, public FrameFeaturePrepareContext {
    public:
        TsaaLifecycleContext()
        {
            inputs.prepared = frame;
            inputs.lease    = {{API::VULKAN, 1, 1}, 0, 1};
            target.output   = {{0, 1}, 1, {32, 24}, PixelFormat::RGBA8_UNORM};
            target.color    = {1, 0};
        }
        RendererInfo GetRendererInfo() const override
        {
            return info;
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
            if (observeStatistics) {
                auto       *value = new TsaaLifecycleShader;
                ShaderPtr   shader(value);
                std::string error;
                if (!value->Init(error))
                    return FrameError{FrameErrorCode::COMPILE_FAILED, std::move(error)};
                return shader;
            }
            return ShaderPtr(new Shader);
        }
        std::variant<FrameError, SamplerPtr> CreateSampler(const Sampler::Descriptor &) override
        {
            return Unexpected();
        }
        std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte> bytes, BufferUsageFlags, uint64_t = 0) override
        {
            if (observeMotion) {
                uploads.emplace_back(bytes.begin(), bytes.end());
                return RasterBufferRange{{1, nextHandle++}, 0, bytes.size()};
            }
            return Unexpected();
        }
        std::variant<FrameError, RasterUniformBinding>
        WriteUniform(uint32_t set, uint32_t binding, std::span<const std::byte> bytes, ShaderResourceType) override
        {
            if (observeStatistics || observeMotion) {
                if (set == shared::MotionBatchBindings::gMotionBatch.set && binding == shared::MotionBatchBindings::gMotionBatch.binding) {
                    if (bytes.size() != sizeof(shared::MotionBatchParams))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Unexpected motion batch size"};
                    shared::MotionBatchParams value;
                    std::memcpy(&value, bytes.data(), bytes.size());
                    motionBatches.push_back(value);
                }
                return RasterUniformBinding{set, binding, {{1, nextHandle++}, 0, bytes.size()}, 0};
            }
            return Unexpected();
        }
        std::variant<FrameError, std::vector<ResolvedRasterDraw>> ResolveDraws(Name tag, Rect2D, PreparedDrawList, const ShaderVariant *) override
        {
            if (observeMotion && tag == Name("motion"))
                return motionDraws;
            return Unexpected();
        }
        std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &) override
        {
            return Unexpected();
        }
        std::variant<FrameError, GraphImageHandle> CreateImage(const Image::Descriptor &) override
        {
            if (observeStatistics || observeMotion)
                return GraphImageHandle{1, nextHandle++};
            return Unexpected();
        }
        std::variant<FrameError, FrameImportedImage> ImportPersistentImage(const FramePersistentImage &,
                                                                           ImageLayout = ImageLayout::SHADER_READ_ONLY) override
        {
            if (observeStatistics)
                return FrameImportedImage{{1, nextHandle++}, true};
            return Unexpected();
        }
        FrameOperationResult CollectImageStatistics(FrameImageStatisticsRequest request) override
        {
            if (!observeStatistics)
                return Unexpected();
            statistics.push_back(std::move(request));
            return FrameOperationComplete{};
        }
        std::variant<FrameError, FramePersistentImage> CreatePersistentImage(const Image::Descriptor &desc) override
        {
            allocations.push_back(desc);
            if (failAllocation && allocations.size() == failAllocation)
                return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Injected persistent-image allocation failure"};
            // These tests exercise version/budget policy; native tests cover graph/GPU borrowers.
            return FramePersistentImage{};
        }
        FrameOperationResult Copy(BufferCopyPass) override
        {
            return Unexpected();
        }
        FrameOperationResult Copy(BufferImageCopyPass) override
        {
            return Unexpected();
        }
        FrameOperationResult Custom(FrameCustomPass) override
        {
            return Unexpected();
        }
        FrameOperationResult ClearImage(ClearImagePass) override
        {
            return Unexpected();
        }
        FrameOperationResult Export(GraphBufferExport) override
        {
            return Unexpected();
        }
        FrameOperationResult Export(GraphImageHandle) override
        {
            if (observeStatistics)
                return FrameOperationComplete{};
            return Unexpected();
        }
        FrameOperationResult Raster(FrameRasterPass pass) override
        {
            if (observeMotion || observeStatistics) {
                passes.push_back(std::move(pass));
                return FrameOperationComplete{};
            }
            return Unexpected();
        }
        FrameOperationResult Compute(FrameComputePass) override
        {
            return Unexpected();
        }
        static FrameError Unexpected()
        {
            return {FrameErrorCode::UNSUPPORTED, "Unexpected lifecycle test graph operation"};
        }
        std::shared_ptr<PreparedFrame>           frame = std::make_shared<PreparedFrame>();
        FrameBuildInputs                         inputs;
        FrameRenderTarget                        target;
        RendererInfo                             info{API::VULKAN, 1, 2};
        std::vector<Image::Descriptor>           allocations;
        size_t                                   failAllocation    = 0;
        bool                                     observeStatistics = false;
        bool                                     observeMotion     = false;
        uint32_t                                 nextHandle        = 1;
        std::vector<FrameImageStatisticsRequest> statistics;
        std::vector<FrameRasterPass>             passes;
        std::vector<ResolvedRasterDraw>          motionDraws;
        std::vector<shared::MotionBatchParams>   motionBatches;
        std::vector<std::vector<std::byte>>      uploads;
    };

    class SceneTsaaLifecycleTest : public testing::Test {
    protected:
        void SetUp() override
        {
            previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
            ShaderCompilerFactory::Get().Register(&compiler);
            ASSERT_TRUE(LoadTestShaderSources(files));
            view.id          = {0, 1};
            view.view.scene  = {0, 1};
            view.view.output = context.target.output.viewport;
            settings.mode    = SceneTsaaMode::TSAA;
        }
        void TearDown() override
        {
            ShaderCompilerFactory::Get().Register(previousCompiler);
        }
        std::variant<FrameError, SceneTsaaRenderer::Session> Start(uint64_t sequence)
        {
            context.frame->packetSequence = sequence;
            ShaderResources resources;
            resources.mode       = ShaderResourceMode::DEVELOPMENT;
            resources.sources    = std::shared_ptr<ShaderFileSystem>(&files, [](ShaderFileSystem *) {});
            const auto prepared  = renderer.Prepare(context, resources);
            if (const auto *error = std::get_if<FrameError>(&prepared))
                return *error;
            return renderer.Begin(context, view, context.target, settings, format, units);
        }
        SceneTsaaRenderer::Session Begin(uint64_t sequence)
        {
            auto result = Start(sequence);
            if (const auto *error = std::get_if<FrameError>(&result)) {
                ADD_FAILURE() << "Sequence " << sequence << ": " << error->message;
                return {};
            }
            return std::move(std::get<SceneTsaaRenderer::Session>(result));
        }
        void Accept(uint64_t sequence)
        {
            const auto session = Begin(sequence);
            ASSERT_TRUE(session.current);
            renderer.OnFrameSubmitted(sequence);
        }
        void ExpectFailure(uint64_t sequence, FrameErrorCode code)
        {
            const auto result = Start(sequence);
            ASSERT_TRUE(std::holds_alternative<FrameError>(result));
            EXPECT_EQ(std::get<FrameError>(result).code, code) << std::get<FrameError>(result).message;
        }
        void Observe(SceneTsaaRenderer::Session &session)
        {
            context.statistics.clear();
            context.passes.clear();
            session.motion = {1, context.nextHandle++};
            const auto result =
                renderer.Resolve(context, session, {1, context.nextHandle++}, {1, context.nextHandle++}, {1, context.nextHandle++}, false);
            ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(result))
                << (std::holds_alternative<FrameError>(result) ? std::get<FrameError>(result).message : "");
            ASSERT_EQ(context.statistics.size(), 1u);
            EXPECT_EQ(context.statistics.front().feature, Name("scene.tsaa"));
            EXPECT_EQ(context.statistics.front().view, session.current->id);
            EXPECT_EQ(context.statistics.front().values.size(), 10u);
            ASSERT_EQ(context.passes.size(), 2u);
            EXPECT_EQ(context.passes.front().profileLabel, "scene.tsaa.resolve");
            EXPECT_EQ(context.passes.front().colors.size(), 2u);
            EXPECT_EQ(context.passes.back().profileLabel, "scene.tsaa.statistics");
            EXPECT_EQ(context.statistics.front().image, context.passes.back().color);
        }
        uint64_t Statistic(const char *name) const
        {
            if (context.statistics.size() != 1) {
                ADD_FAILURE() << "Missing statistics request";
                return 0;
            }
            const auto &values = context.statistics.front().values;
            const auto  found  = std::ranges::find(values, Name(name), &FrameStatisticValue::name);
            if (found == values.end()) {
                ADD_FAILURE() << "Missing statistic: " << name;
                return 0;
            }
            EXPECT_EQ(std::ranges::count(values, Name(name), &FrameStatisticValue::name), 1);
            return found->value;
        }
        void Objects(uint32_t count)
        {
            view.draws.resize(count);
            for (uint32_t i = 0; i < count; ++i)
                view.draws[i].entity = {{0, 1}, {i, 1}};
        }
        ShaderPtr MotionShader(bool skinned = false)
        {
            ShaderReflection reflection;
            for (const auto *schema : {&shared::GetMotionPassReflection(), &shared::GetSceneBatchReflection(), &shared::GetMotionBatchReflection(),
                                       &shared::GetSkinningBatchReflection(), &shared::GetPreviousSkinReflection()}) {
                if (!skinned && (schema == &shared::GetSkinningBatchReflection() || schema == &shared::GetPreviousSkinReflection()))
                    continue;
                reflection.resources.insert(reflection.resources.end(), schema->resources.begin(), schema->resources.end());
                reflection.blocks.insert(reflection.blocks.end(), schema->blocks.begin(), schema->blocks.end());
            }
            auto       *shader = new TsaaLifecycleShader;
            ShaderPtr   result(shader);
            std::string error;
            if (!shader->Init(error, std::move(reflection))) {
                ADD_FAILURE() << error;
                return {};
            }
            return result;
        }
        ResolvedRasterDraw MotionDraw(uint32_t index, const ShaderPtr &shader)
        {
            ResolvedRasterDraw draw;
            draw.entity                   = view.draws[index].entity;
            draw.world                    = view.draws[index].world;
            draw.draw.shader              = shader;
            draw.draw.command.vertexCount = index + 3;
            draw.draw.depth               = {.test = true, .write = true, .compare = CompareOp::LESS};
            return draw;
        }
        test::TestShaderCompiler compiler;
        IShaderCompiler         *previousCompiler = nullptr;
        ShaderFileSystem         files;
        TsaaLifecycleContext     context;
        SceneTsaaRenderer        renderer;
        PreparedViewData         view;
        SceneTsaaSettings        settings;
        PixelFormat              format = PixelFormat::RGBA16_SFLOAT;
        RenderExposureMode       units  = RenderExposureMode::RELATIVE_STOPS;
    };
} // namespace

TEST_F(SceneTsaaLifecycleTest, ConcurrentCandidatesShareParentAndOlderSubmissionCannotRegress)
{
    Accept(1);
    auto first  = Begin(2);
    auto second = Begin(3);
    ASSERT_TRUE(first.current && second.current && first.previous && second.previous);
    EXPECT_EQ(first.previous, second.previous);
    EXPECT_EQ(first.previous->sequence, 1u);
    EXPECT_EQ(first.current->phase, 1u);
    EXPECT_EQ(second.current->phase, 1u);
    EXPECT_NE(first.current->storage, second.current->storage);
    EXPECT_NE(first.current->storage, first.previous->storage);
    renderer.OnFrameSubmitted(3);
    renderer.OnFrameSubmitted(2);
    first     = {};
    second    = {};
    auto next = Begin(4);
    ASSERT_TRUE(next.previous);
    EXPECT_EQ(next.previous->sequence, 3u);
    EXPECT_EQ(next.current->phase, 2u);
    renderer.OnFrameDiscarded(4);
    next       = {};
    auto retry = Begin(5);
    ASSERT_TRUE(retry.previous);
    EXPECT_EQ(retry.previous->sequence, 3u);
    EXPECT_EQ(retry.current->phase, 2u);
}

TEST_F(SceneTsaaLifecycleTest, DuplicateAndUnrenderableViewsLeaveAcceptedHistoryUntouched)
{
    Accept(1);
    auto candidate = Begin(2);
    ASSERT_TRUE(candidate.current);
    ExpectFailure(2, FrameErrorCode::INVALID_ARGUMENT);
    renderer.OnFrameDiscarded(2);
    candidate                          = {};
    context.target.output.extent.width = 0;
    ExpectFailure(3, FrameErrorCode::UNSUPPORTED);
    context.target.output.extent   = {32, 24};
    context.target.exportRequested = true;
    ExpectFailure(4, FrameErrorCode::UNSUPPORTED);
    context.target.exportRequested = false;
    auto recovered                 = Begin(7);
    ASSERT_TRUE(recovered.previous);
    EXPECT_EQ(recovered.previous->sequence, 1u);
    EXPECT_EQ(recovered.current->phase, 1u);
    EXPECT_FLOAT_EQ(recovered.params.temporal.y, 0);
}

TEST_F(SceneTsaaLifecycleTest, DisableIsTransactionalAndOrdersLaterCandidates)
{
    Accept(1);
    renderer.Disable(2, view.id);
    auto afterDisable = Begin(3);
    ASSERT_TRUE(afterDisable.current);
    EXPECT_FALSE(afterDisable.previous);
    EXPECT_EQ(afterDisable.current->phase, 0u);
    renderer.OnFrameDiscarded(3);
    afterDisable = {};
    renderer.OnFrameDiscarded(2);
    auto recovered = Begin(4);
    ASSERT_TRUE(recovered.previous);
    EXPECT_EQ(recovered.previous->sequence, 1u);
    renderer.OnFrameSubmitted(4);
    recovered = {};
    renderer.Disable(2, view.id);
    renderer.OnFrameSubmitted(2);
    auto preserved = Begin(5);
    ASSERT_TRUE(preserved.previous);
    EXPECT_EQ(preserved.previous->sequence, 4u);
    renderer.OnFrameDiscarded(5);
    preserved = {};
    renderer.Disable(6, view.id);
    renderer.Disable(6, view.id);
    ExpectFailure(6, FrameErrorCode::INVALID_ARGUMENT);
    renderer.OnFrameSubmitted(6);
    auto fresh = Begin(7);
    ASSERT_TRUE(fresh.current);
    EXPECT_FALSE(fresh.previous);
    EXPECT_EQ(fresh.current->phase, 0u);
}

TEST_F(SceneTsaaLifecycleTest, IndependentViewsAndGenerationsSurviveSelectiveRetirement)
{
    Accept(1);
    const ViewId original = view.id;
    view.id               = {1, 1};
    view.view.scene       = {1, 1};
    Accept(2);
    const ViewId other = view.id;
    view.id            = original;
    view.view.scene    = {0, 1};
    auto stale         = Begin(3);
    ASSERT_TRUE(stale.current);
    renderer.OnViewDestroyed(original);
    renderer.OnFrameSubmitted(3);
    stale            = {};
    view.id          = {original.index, original.generation + 1};
    auto replacement = Begin(4);
    ASSERT_TRUE(replacement.current);
    EXPECT_FALSE(replacement.previous);
    renderer.OnFrameSubmitted(4);
    replacement = {};
    renderer.OnSceneDestroyed({0, 1});
    view.id         = other;
    view.view.scene = {1, 1};
    auto unaffected = Begin(5);
    ASSERT_TRUE(unaffected.previous);
    EXPECT_EQ(unaffected.previous->sequence, 2u);
    EXPECT_EQ(unaffected.current->phase, 1u);
    renderer.OnFrameDiscarded(5);
    unaffected = {};
    renderer.OnSceneDestroyed({1, 1});
    auto afterScene = Begin(6);
    ASSERT_TRUE(afterScene.current);
    EXPECT_FALSE(afterScene.previous);
}

TEST_F(SceneTsaaLifecycleTest, DuplicateDisableCannotReplaceAnExistingCandidate)
{
    Accept(1);
    auto candidate = Begin(2);
    ASSERT_TRUE(candidate.current);
    renderer.Disable(2, view.id);
    renderer.OnFrameSubmitted(2);
    candidate = {};
    auto next = Begin(3);
    ASSERT_TRUE(next.previous);
    EXPECT_EQ(next.previous->sequence, 2u);
    EXPECT_EQ(next.current->phase, 2u);
}

TEST_F(SceneTsaaLifecycleTest, RetiringOldSceneKeepsReassignedViewsCandidateAndAcceptedVersion)
{
    for (const bool submitReplacementFirst : {false, true}) {
        SCOPED_TRACE(submitReplacementFirst);
        renderer.Reset();
        view.view.scene = {0, 1};
        Accept(1);
        auto oldCandidate = Begin(2);
        view.view.scene   = {1, 1};
        auto replacement  = Begin(3);
        ASSERT_TRUE(replacement.current);
        EXPECT_FALSE(replacement.previous);
        if (submitReplacementFirst)
            renderer.OnFrameSubmitted(3);
        renderer.OnSceneDestroyed({0, 1});
        renderer.OnFrameSubmitted(2);
        renderer.OnFrameSubmitted(3);
        oldCandidate = {};
        replacement  = {};
        auto next    = Begin(4);
        ASSERT_TRUE(next.previous);
        EXPECT_EQ(next.previous->sequence, 3u);
        EXPECT_EQ(next.previous->view.scene, (SceneId{1, 1}));
        EXPECT_EQ(next.current->phase, 1u);
        renderer.OnFrameDiscarded(4);
    }
}

TEST_F(SceneTsaaLifecycleTest, MotionMatchesReorderedEntitiesAndOverwritesAllMetadataChannels)
{
    Objects(3);
    for (uint32_t index = 0; index < 3; ++index)
        view.draws[index].world.v[12] = float(index + 1);
    Accept(1);
    context.observeMotion = true;
    const auto shader     = MotionShader();
    ASSERT_TRUE(shader);
    std::vector<ResolvedRasterDraw> opaque;
    for (uint32_t index = 0; index < 3; ++index) {
        view.draws[index].world.v[12] += 10;
        opaque.push_back(MotionDraw(index, shader));
    }
    for (const uint32_t index : {2u, 0u, 1u}) {
        auto draw                 = opaque[index];
        draw.draw.blend.blendEn   = true;
        draw.draw.blend.writeMask = 1;
        context.motionDraws.push_back(std::move(draw));
    }
    auto       session = Begin(2);
    const auto result  = renderer.Motion(context, view, session, {1, 99}, opaque);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(result))
        << (std::holds_alternative<FrameError>(result) ? std::get<FrameError>(result).message : "");
    EXPECT_FALSE(session.unknownMotion);
    ASSERT_EQ(context.passes.size(), 1u);
    ASSERT_TRUE(context.passes.front().depth);
    EXPECT_TRUE(context.passes.front().depth->readOnly);
    ASSERT_EQ(context.passes.front().draws.size(), 3u);
    ASSERT_EQ(context.motionBatches.size(), 3u);
    for (uint32_t index = 0; index < 3; ++index) {
        const auto &draw = context.passes.front().draws[index];
        EXPECT_EQ(draw.command.vertexCount, index + 3);
        EXPECT_FALSE(draw.blend.blendEn);
        EXPECT_EQ(draw.blend.writeMask, 0xFu);
        EXPECT_TRUE(draw.depth.test);
        EXPECT_FALSE(draw.depth.write);
        EXPECT_EQ(draw.depth.compare, CompareOp::EQUAL);
        EXPECT_FLOAT_EQ(context.motionBatches[index].valid.x, 1);
        EXPECT_FLOAT_EQ(context.motionBatches[index].previousWorld.v[12], float(index + 1));
    }
}

TEST_F(SceneTsaaLifecycleTest, MissingBlendedOrDepthlessMotionFallsBackAndDuplicateMotionFails)
{
    Objects(4);
    Accept(1);
    context.observeMotion = true;
    const auto shader     = MotionShader();
    ASSERT_TRUE(shader);
    std::vector<ResolvedRasterDraw> opaque;
    for (uint32_t index = 0; index < 4; ++index) {
        opaque.push_back(MotionDraw(index, shader));
        context.motionDraws.push_back(opaque.back());
    }
    context.motionDraws.front().entity.scene.generation++;
    opaque[1].draw.blend.blendEn = true;
    opaque[2].draw.depth.test    = false;
    opaque[3].draw.depth.write   = false;
    auto       session           = Begin(2);
    const auto result            = renderer.Motion(context, view, session, {1, 99}, opaque);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(result));
    EXPECT_TRUE(session.unknownMotion);
    ASSERT_EQ(context.passes.size(), 1u);
    EXPECT_TRUE(context.passes.front().draws.empty());
    renderer.OnFrameDiscarded(2);
    session = {};

    context.motionDraws.push_back(context.motionDraws.back());
    auto       retry     = Begin(3);
    const auto duplicate = renderer.Motion(context, view, retry, {1, 99}, opaque);
    ASSERT_TRUE(std::holds_alternative<FrameError>(duplicate));
    EXPECT_EQ(std::get<FrameError>(duplicate).code, FrameErrorCode::INVALID_ARGUMENT);
}

TEST_F(SceneTsaaLifecycleTest, MotionRejectsChangedObjectCompatibilityAndUsesTheAcceptedPose)
{
    const std::vector<std::pair<const char *, std::function<void()>>> changes{
        {"unchanged", [] {}},
        {"mesh revision", [&] { ++view.draws.front().mesh.resource.revision; }},
        {"material revision", [&] { ++view.draws.front().material.resource.revision; }},
        {"lod", [&] { ++view.draws.front().lod; }},
        {"submesh", [&] { ++view.draws.front().subMesh; }},
        {"reset", [&] { ++view.draws.front().temporalReset; }},
        {"entity generation", [&] { ++view.draws.front().entity.entity.generation; }},
        {"skin removed", [&] { view.draws.front().skinning = UINT32_MAX; }},
        {"pose capacity",
         [&] {
             auto skin = std::make_shared<RenderSkinningData>(*view.skinning->front());
             skin->matrices.resize(4, RenderIdentityMatrix());
             view.skinning = std::make_shared<std::vector<std::shared_ptr<const RenderSkinningData>>>(1, std::move(skin));
         }},
        {"instance generation", [&] {
             auto skin                = std::make_shared<RenderSkinningData>(*view.skinning->front());
             skin->instanceGeneration = Uuid::CreateWithSeed(1);
             view.skinning            = std::make_shared<std::vector<std::shared_ptr<const RenderSkinningData>>>(1, std::move(skin));
         }}};
    for (const auto &[name, change] : changes) {
        SCOPED_TRACE(name);
        renderer.Reset();
        context = TsaaLifecycleContext{};
        view.draws.clear();
        Objects(1);
        auto oldPose = std::make_shared<RenderSkinningData>();
        oldPose->matrices.resize(2, RenderIdentityMatrix());
        oldPose->matrices.front().v[12] = 3;
        view.skinning                   = std::make_shared<std::vector<std::shared_ptr<const RenderSkinningData>>>(1, oldPose);
        view.draws.front().skinning     = 0;
        Accept(1);
        auto currentPose                    = std::make_shared<RenderSkinningData>(*oldPose);
        currentPose->matrices.front().v[12] = 7;
        ++currentPose->poseRevision;
        view.skinning  = std::make_shared<std::vector<std::shared_ptr<const RenderSkinningData>>>(1, currentPose);
        auto discarded = Begin(2);
        renderer.OnFrameDiscarded(2);
        discarded = {};
        change();
        context.observeMotion = true;
        const auto shader     = MotionShader(view.draws.front().skinning != UINT32_MAX);
        ASSERT_TRUE(shader);
        const auto draw     = MotionDraw(0, shader);
        context.motionDraws = {draw};
        auto       session  = Begin(3);
        const auto result   = renderer.Motion(context, view, session, {1, 99}, std::span{&draw, 1});
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(result))
            << (std::holds_alternative<FrameError>(result) ? std::get<FrameError>(result).message : "");
        ASSERT_EQ(context.motionBatches.size(), 1u);
        const bool compatible = std::string_view(name) == "unchanged";
        EXPECT_FLOAT_EQ(context.motionBatches.front().valid.x, compatible ? 1.f : 0.f);
        if (view.draws.front().skinning != UINT32_MAX) {
            ASSERT_EQ(context.uploads.size(), compatible ? 2u : 1u);
            const auto &previous = compatible ? oldPose : view.skinning->front();
            EXPECT_EQ(context.uploads.back().size(), previous->matrices.size() * sizeof(Matrix4));
            EXPECT_EQ(std::memcmp(context.uploads.back().data(), previous->matrices.data(), context.uploads.back().size()), 0);
        }
        renderer.OnFrameDiscarded(3);
    }
}

TEST_F(SceneTsaaLifecycleTest, MotionReusesSkinningUploadCacheAcrossDrawsAndPasses)
{
    Objects(3);
    auto oldPose = std::make_shared<RenderSkinningData>();
    oldPose->matrices.resize(2, RenderIdentityMatrix());
    oldPose->matrices.front().v[12] = 3.f;
    view.skinning                   = std::make_shared<std::vector<std::shared_ptr<const RenderSkinningData>>>(1, oldPose);
    for (auto &draw : view.draws)
        draw.skinning = 0;
    Accept(1);

    auto currentPose                    = std::make_shared<RenderSkinningData>(*oldPose);
    currentPose->matrices.front().v[12] = 7.f;
    ++currentPose->poseRevision;
    view.skinning         = std::make_shared<std::vector<std::shared_ptr<const RenderSkinningData>>>(1, currentPose);
    context.observeMotion = true;
    const auto shader     = MotionShader(true);
    ASSERT_TRUE(shader);
    std::vector<ResolvedRasterDraw> draws;
    for (uint32_t i = 0; i < 3; ++i)
        draws.push_back(MotionDraw(i, shader));
    context.motionDraws = draws;

    SceneTsaaRenderer::SkinningUploadCache cache;
    const RasterBufferRange                preUploaded{{1, 77}, 64, currentPose->matrices.size() * sizeof(Matrix4)};
    cache.emplace(currentPose.get(), preUploaded);
    auto       session = Begin(2);
    const auto result  = renderer.Motion(context, view, session, {1, 99}, draws, &cache);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(result));
    // Current pose hits pre-populated cache; previous pose is uploaded once and reused across all 3 draws.
    EXPECT_EQ(context.uploads.size(), 1u);
    EXPECT_EQ(cache.size(), 2u);
    ASSERT_EQ(context.passes.size(), 1u);
    ASSERT_EQ(context.passes.front().draws.size(), 3u);
    EXPECT_TRUE(context.passes.front().depth.has_value());
    EXPECT_TRUE(context.passes.front().depth->readOnly);
    const auto cachedPrev = cache.at(oldPose.get());
    for (const auto &boundDraw : context.passes.front().draws) {
        const auto &resolved = ResolveRasterBindings(boundDraw);
        ASSERT_EQ(resolved.storage.size(), 2u);
        EXPECT_EQ(resolved.storage[0].range.buffer, preUploaded.buffer);
        EXPECT_EQ(resolved.storage[0].range.offset, preUploaded.offset);
        EXPECT_EQ(resolved.storage[1].range.buffer, cachedPrev.buffer);
        EXPECT_EQ(resolved.storage[1].range.offset, cachedPrev.offset);
    }
    renderer.OnFrameDiscarded(2);
}

TEST_F(SceneTsaaLifecycleTest, CompatibilityChangesSeedThenRecover)
{
    const std::vector<std::pair<const char *, std::function<void()>>> changes{
        {"cut", [&] { ++view.view.temporalReset; }},
        {"FOV", [&] { view.view.projection.v[0] = 1.5f; }},
        {"depth", [&] { view.view.depthMode = RenderDepthMode::REVERSE; }},
        {"extent", [&] { ++context.target.output.extent.width; }},
        {"mapping", [&] { context.target.logicalToClip.v[0] = -1; }},
        {"history format", [&] { format = PixelFormat::RGBA32_SFLOAT; }},
        {"units", [&] { units = RenderExposureMode::EV100; }},
        {"scene generation", [&] { ++view.view.scene.generation; }},
        {"view generation", [&] { ++view.id.generation; }},
        {"output generation",
         [&] {
             ++view.view.output.generation;
             ++context.target.output.viewport.generation;
         }},
        {"surface generation", [&] { ++context.target.output.surfaceRevision; }},
        {"context generation", [&] { ++context.inputs.lease.context.contextId; }},
        {"device generation",
         [&] {
             ++context.info.deviceEpoch;
             ++context.inputs.lease.context.deviceEpoch;
         }},
    };
    for (const auto &[name, change] : changes) {
        SCOPED_TRACE(name);
        renderer.Reset();
        context          = TsaaLifecycleContext{};
        view             = {};
        view.id          = {0, 1};
        view.view.scene  = {0, 1};
        view.view.output = context.target.output.viewport;
        format           = PixelFormat::RGBA16_SFLOAT;
        units            = RenderExposureMode::RELATIVE_STOPS;
        Accept(1);
        change();
        auto reset = Begin(2);
        ASSERT_TRUE(reset.current);
        EXPECT_FALSE(reset.previous);
        EXPECT_GT(reset.params.temporal.y, 0);
        EXPECT_EQ(reset.current->phase, 0u);
        renderer.OnFrameSubmitted(2);
        reset          = {};
        auto recovered = Begin(3);
        ASSERT_TRUE(recovered.previous);
        EXPECT_EQ(recovered.previous->sequence, 2u);
        EXPECT_EQ(recovered.current->phase, 1u);
        EXPECT_FLOAT_EQ(recovered.params.temporal.y, 0);
        renderer.OnFrameDiscarded(3);
    }
}

TEST_F(SceneTsaaLifecycleTest, OrdinaryMotionAndFilterChangesKeepHistory)
{
    Accept(1);
    view.view.view.v[12]       = .125f;
    view.view.cameraPosition.x = -.125f;
    settings.historyWeight     = .7f;
    settings.varianceGamma     = 1.5f;
    settings.sharpen           = .6f;
    settings.debug             = SceneTsaaDebug::HISTORY_WEIGHT;
    auto moved                 = Begin(2);
    ASSERT_TRUE(moved.previous);
    EXPECT_EQ(moved.previous->sequence, 1u);
    EXPECT_EQ(moved.current->phase, 1u);
    EXPECT_FLOAT_EQ(moved.params.temporal.y, 0);
}

TEST_F(SceneTsaaLifecycleTest, PerViewCapacityRejectsAllHeldSlotsAndReusesAfterRelease)
{
    auto first  = Begin(1);
    auto second = Begin(2);
    auto third  = Begin(3);
    ASSERT_TRUE(first.current && second.current && third.current);
    const auto *releasedStorage = first.current->storage.get();
    EXPECT_NE(first.current->storage, second.current->storage);
    EXPECT_NE(first.current->storage, third.current->storage);
    EXPECT_NE(second.current->storage, third.current->storage);
    const auto allocationCount = context.allocations.size();
    ExpectFailure(4, FrameErrorCode::OUT_OF_MEMORY);
    EXPECT_EQ(context.allocations.size(), allocationCount);
    renderer.OnFrameDiscarded(1);
    ExpectFailure(5, FrameErrorCode::OUT_OF_MEMORY);
    first       = {};
    auto reused = Begin(6);
    ASSERT_TRUE(reused.current);
    EXPECT_EQ(reused.current->storage.get(), releasedStorage);
    EXPECT_EQ(context.allocations.size(), allocationCount);
    view.id          = {1, 1};
    auto independent = Begin(7);
    ASSERT_TRUE(independent.current);
    EXPECT_NE(independent.current->storage, reused.current->storage);
}

TEST_F(SceneTsaaLifecycleTest, AggregateImageBudgetIncludesHeldVersionsAcrossReset)
{
    constexpr uint64_t budget = 512ull * 1024 * 1024;
    for (const auto historyFormat : {PixelFormat::RGBA16_SFLOAT, PixelFormat::RGBA32_SFLOAT}) {
        SCOPED_TRACE(static_cast<uint32_t>(historyFormat));
        renderer.Reset();
        format                       = historyFormat;
        const uint64_t stride        = format == PixelFormat::RGBA16_SFLOAT ? 12 : 20;
        context.target.output.extent = {static_cast<uint32_t>(budget / stride), 1};
        auto full                    = Begin(1);
        ASSERT_TRUE(full.current);
        EXPECT_EQ(full.current->storage->bytes, budget - budget % stride);
        renderer.OnFrameSubmitted(1);
        renderer.Reset();
        view.id                      = {1, 1};
        context.target.output.extent = {1, 1};
        ExpectFailure(2, FrameErrorCode::OUT_OF_MEMORY);
        full           = {};
        auto recovered = Begin(3);
        ASSERT_TRUE(recovered.current);
        EXPECT_FALSE(recovered.previous);
        renderer.OnFrameDiscarded(3);
        recovered                    = {};
        context.target.output.extent = {static_cast<uint32_t>(budget / stride + 1), 1};
        ExpectFailure(4, FrameErrorCode::OUT_OF_MEMORY);
        context.target.output.extent = {std::numeric_limits<uint32_t>::max(), std::numeric_limits<uint32_t>::max()};
        ExpectFailure(5, FrameErrorCode::OUT_OF_MEMORY);
    }
}

TEST_F(SceneTsaaLifecycleTest, FailedColorOrDepthAllocationDoesNotConsumeCandidateOrPhase)
{
    for (size_t failureOffset : {1u, 2u}) {
        SCOPED_TRACE(failureOffset);
        renderer.Reset();
        Accept(1);
        context.failAllocation = context.allocations.size() + failureOffset;
        ExpectFailure(2, FrameErrorCode::OUT_OF_MEMORY);
        context.failAllocation = 0;
        auto recovered         = Begin(2);
        ASSERT_TRUE(recovered.previous);
        EXPECT_EQ(recovered.previous->sequence, 1u);
        EXPECT_EQ(recovered.current->phase, 1u);
        renderer.OnFrameDiscarded(2);
        recovered = {};
    }
}

TEST_F(SceneTsaaLifecycleTest, PoseSnapshotBudgetRejectsBeforeImageAllocationAndRecovers)
{
    auto skin = std::make_shared<RenderSkinningData>();
    skin->matrices.resize(512, RenderIdentityMatrix());
    view.skinning = std::make_shared<std::vector<std::shared_ptr<const RenderSkinningData>>>(1, skin);
    PreparedDrawPacket object;
    object.entity   = {{0, 1}, {0, 1}};
    object.skinning = 0;
    view.draws.push_back(object);
    auto probe = Begin(1);
    ASSERT_TRUE(probe.current);
    const uint64_t objectBytes = probe.current->snapshotBytes;
    ASSERT_GT(objectBytes, 512u * sizeof(Matrix4));
    renderer.OnFrameDiscarded(1);
    probe                     = {};
    constexpr uint64_t budget = 64ull * 1024 * 1024;
    const auto         count  = static_cast<uint32_t>(budget / objectBytes);
    ASSERT_LT(count, 16384u);
    view.draws.resize(count, object);
    for (uint32_t i = 0; i < count; ++i)
        view.draws[i].entity.entity.index = i;
    auto full = Begin(2);
    ASSERT_TRUE(full.current);
    EXPECT_LE(full.current->snapshotBytes, budget);
    EXPECT_GT(full.current->snapshotBytes + objectBytes, budget);
    view.draws.resize(1);
    const auto allocationCount = context.allocations.size();
    ExpectFailure(3, FrameErrorCode::OUT_OF_MEMORY);
    EXPECT_EQ(context.allocations.size(), allocationCount);
    full = {};
    renderer.OnFrameDiscarded(2);
    auto recovered = Begin(4);
    ASSERT_TRUE(recovered.current);
    EXPECT_EQ(recovered.current->snapshotBytes, objectBytes);
    EXPECT_FALSE(recovered.previous);
}

TEST_F(SceneTsaaLifecycleTest, StatisticsKeepHighWaterAfterCandidatesReleaseAndReset)
{
    context.observeStatistics = settings.statistics = true;
    Objects(1);
    auto first = Begin(1);
    ASSERT_TRUE(first.current);
    const uint64_t imageBytes  = first.current->storage->bytes;
    const uint64_t objectBytes = first.current->snapshotBytes;
    ASSERT_GT(imageBytes, 12u);
    ASSERT_GT(objectBytes, 0u);
    ASSERT_NO_FATAL_FAILURE(Observe(first));
    EXPECT_EQ(Statistic("historyBytes"), imageBytes);
    EXPECT_EQ(Statistic("historySlots"), 1u);
    EXPECT_EQ(Statistic("snapshotBytes"), objectBytes);
    EXPECT_EQ(Statistic("historyBytesHighWater"), imageBytes);
    EXPECT_EQ(Statistic("historySlotsHighWater"), 1u);
    EXPECT_EQ(Statistic("snapshotBytesHighWater"), objectBytes);
    renderer.OnFrameSubmitted(1);
    first = {};

    Objects(2);
    auto second = Begin(2);
    auto third  = Begin(3);
    ASSERT_TRUE(second.current && third.current);
    ASSERT_NO_FATAL_FAILURE(Observe(third));
    EXPECT_EQ(Statistic("historyBytes"), 3 * imageBytes);
    EXPECT_EQ(Statistic("historySlots"), 3u);
    EXPECT_EQ(Statistic("snapshotBytes"), 5 * objectBytes);
    EXPECT_EQ(Statistic("historyBytesHighWater"), 3 * imageBytes);
    EXPECT_EQ(Statistic("historySlotsHighWater"), 3u);
    EXPECT_EQ(Statistic("snapshotBytesHighWater"), 5 * objectBytes);
    second = {};
    third  = {};
    renderer.OnFrameDiscarded(2);
    renderer.OnFrameDiscarded(3);
    renderer.Reset();

    Objects(0);
    context.target.output.extent = {1, 1};
    auto small                   = Begin(4);
    ASSERT_TRUE(small.current);
    ASSERT_NO_FATAL_FAILURE(Observe(small));
    EXPECT_EQ(Statistic("historyBytes"), 12u);
    EXPECT_EQ(Statistic("historySlots"), 1u);
    EXPECT_EQ(Statistic("snapshotBytes"), 0u);
    EXPECT_EQ(Statistic("historyBytesHighWater"), 3 * imageBytes);
    EXPECT_EQ(Statistic("historySlotsHighWater"), 3u);
    EXPECT_EQ(Statistic("snapshotBytesHighWater"), 5 * objectBytes);
    small = {};
    renderer.Reset();

    renderer         = SceneTsaaRenderer{};
    auto replacement = Begin(5);
    ASSERT_TRUE(replacement.current);
    ASSERT_NO_FATAL_FAILURE(Observe(replacement));
    EXPECT_EQ(Statistic("historyBytesHighWater"), 12u);
    EXPECT_EQ(Statistic("historySlotsHighWater"), 1u);
    EXPECT_EQ(Statistic("snapshotBytesHighWater"), 0u);
}

TEST_F(SceneTsaaLifecycleTest, AllocationFailureRetainsPartialImageAndCandidateSnapshotPeaks)
{
    context.observeStatistics = settings.statistics = true;
    for (const size_t failureOffset : {1u, 2u}) {
        SCOPED_TRACE(failureOffset);
        renderer                     = SceneTsaaRenderer{};
        context.target.output.extent = {1, 1};
        Objects(1);
        auto seed = Begin(1);
        ASSERT_TRUE(seed.current);
        const uint64_t objectBytes = seed.current->snapshotBytes;
        renderer.OnFrameSubmitted(1);

        Objects(3);
        context.target.output.extent = {32, 24};
        context.failAllocation       = context.allocations.size() + failureOffset;
        ExpectFailure(2, FrameErrorCode::OUT_OF_MEMORY);
        ASSERT_NO_FATAL_FAILURE(Observe(seed));
        EXPECT_EQ(Statistic("historyBytes"), 12u);
        EXPECT_EQ(Statistic("historySlots"), 1u);
        EXPECT_EQ(Statistic("snapshotBytes"), objectBytes);
        EXPECT_EQ(Statistic("historyBytesHighWater"), failureOffset == 1 ? 12u : 12u + 32u * 24u * 8u);
        EXPECT_EQ(Statistic("historySlotsHighWater"), 1u);
        EXPECT_EQ(Statistic("snapshotBytesHighWater"), 4 * objectBytes);
        seed                   = {};
        context.failAllocation = 0;
        Objects(0);
        context.target.output.extent = {1, 1};
        auto recovered               = Begin(3);
        ASSERT_TRUE(recovered.current && recovered.previous);
        EXPECT_EQ(recovered.previous->sequence, 1u);
        EXPECT_EQ(recovered.current->phase, 1u);
        ASSERT_NO_FATAL_FAILURE(Observe(recovered));
        const uint64_t expectedImagePeak = failureOffset == 1 ? 24 : 12 + 32 * 24 * 8;
        EXPECT_EQ(Statistic("historyBytes"), 24u);
        EXPECT_EQ(Statistic("historySlots"), 2u);
        EXPECT_EQ(Statistic("snapshotBytes"), objectBytes);
        EXPECT_EQ(Statistic("historyBytesHighWater"), expectedImagePeak);
        EXPECT_EQ(Statistic("historySlotsHighWater"), 2u);
        EXPECT_EQ(Statistic("snapshotBytesHighWater"), 4 * objectBytes);
        recovered = {};
        renderer.OnFrameDiscarded(3);
        renderer.Reset();

        auto afterReset = Begin(4);
        ASSERT_TRUE(afterReset.current);
        ASSERT_NO_FATAL_FAILURE(Observe(afterReset));
        EXPECT_EQ(Statistic("historyBytes"), 12u);
        EXPECT_EQ(Statistic("snapshotBytes"), 0u);
        EXPECT_EQ(Statistic("historyBytesHighWater"), expectedImagePeak);
        EXPECT_EQ(Statistic("historySlotsHighWater"), 2u);
        EXPECT_EQ(Statistic("snapshotBytesHighWater"), 4 * objectBytes);
    }
}

TEST_F(SceneTsaaLifecycleTest, FailedSnapshotAssemblyCountsOnlySuccessfullyInsertedObjects)
{
    context.observeStatistics = settings.statistics = true;
    Objects(3);
    view.draws.back().entity = view.draws[1].entity;
    ExpectFailure(1, FrameErrorCode::INVALID_ARGUMENT);
    EXPECT_TRUE(context.allocations.empty());
    Objects(1);
    auto recovered = Begin(2);
    ASSERT_TRUE(recovered.current);
    const uint64_t objectBytes = recovered.current->snapshotBytes;
    ASSERT_NO_FATAL_FAILURE(Observe(recovered));
    EXPECT_EQ(Statistic("snapshotBytes"), objectBytes);
    EXPECT_EQ(Statistic("snapshotBytesHighWater"), 2 * objectBytes);
    EXPECT_EQ(Statistic("historySlotsHighWater"), 1u);
    EXPECT_EQ(Statistic("historyBytesHighWater"), recovered.current->storage->bytes);
}

TEST_F(SceneTsaaLifecycleTest, ViewAndObjectLimitsRemainTransactional)
{
    for (uint32_t i = 0; i < 64; ++i) {
        view.id.index        = i;
        const auto candidate = Begin(1);
        ASSERT_TRUE(candidate.current);
    }
    renderer.OnFrameSubmitted(1);
    view.id.index = 64;
    ExpectFailure(2, FrameErrorCode::OUT_OF_MEMORY);
    renderer.OnViewDestroyed({0, 1});
    Accept(3);
    renderer.Reset();
    view.draws.resize(16385);
    ExpectFailure(4, FrameErrorCode::OUT_OF_MEMORY);
    view.draws.resize(2);
    view.draws[0].entity = {{0, 1}, {0, 1}};
    view.draws[1].entity = view.draws[0].entity;
    ExpectFailure(5, FrameErrorCode::INVALID_ARGUMENT);
    view.draws.resize(1);
    view.draws.front().skinning = 0;
    ExpectFailure(6, FrameErrorCode::INVALID_ARGUMENT);
    view.draws.front().skinning = UINT32_MAX;
    auto recovered              = Begin(7);
    ASSERT_TRUE(recovered.current);
    EXPECT_FALSE(recovered.previous);
    EXPECT_EQ(recovered.current->phase, 0u);
}

TEST_F(SceneTsaaLifecycleTest, DestroyedOrDisabledViewReclaimsPoolStorageWhileAnotherViewReuses)
{
    context.observeStatistics = settings.statistics = true;
    view.id                                         = {0, 1};
    context.target.output.extent                    = {64, 48};
    const uint64_t largeBytes                       = 64ull * 48 * 12;
    auto           view0Seed                        = Begin(1);
    ASSERT_TRUE(view0Seed.current);
    view.id                      = {1, 1};
    context.target.output.extent = {16, 16};
    const uint64_t smallBytes    = 16ull * 16 * 12;
    auto           view1Seed     = Begin(1);
    ASSERT_TRUE(view1Seed.current);
    renderer.OnFrameSubmitted(1);
    view0Seed = {};
    view1Seed = {};

    // Give View 1 a second reusable slot so subsequent frames hit its fast reuse path.
    auto view1Second = Begin(2);
    ASSERT_TRUE(view1Second.current);
    renderer.OnFrameSubmitted(2);
    view1Second = {};

    // Destroy View 0 while View 1 keeps reusing its existing slots: View 0's unborrowed storage must be reclaimed.
    renderer.OnViewDestroyed({0, 1});
    auto view1Reused = Begin(3);
    ASSERT_TRUE(view1Reused.current);
    ASSERT_NO_FATAL_FAILURE(Observe(view1Reused));
    EXPECT_EQ(Statistic("historyBytes"), 2 * smallBytes);
    EXPECT_EQ(Statistic("historySlots"), 2u);
    EXPECT_EQ(Statistic("historyBytesHighWater"), largeBytes + 2 * smallBytes);
    renderer.OnFrameSubmitted(3);
    view1Reused = {};

    // Disable View 1 and accept: once unborrowed, View 1's storage must also be reclaimed.
    renderer.Disable(4, {1, 1});
    renderer.OnFrameSubmitted(4);
    view.id                      = {2, 1};
    context.target.output.extent = {8, 8};
    const uint64_t tinyBytes     = 8ull * 8 * 12;
    auto           view2Seed     = Begin(5);
    ASSERT_TRUE(view2Seed.current);
    ASSERT_NO_FATAL_FAILURE(Observe(view2Seed));
    EXPECT_EQ(Statistic("historyBytes"), tinyBytes);
    EXPECT_EQ(Statistic("historySlots"), 1u);
}
