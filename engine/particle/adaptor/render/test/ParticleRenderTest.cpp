#include <aurora/adaptor/renderer/RenderSceneBridge.h>
#include <aurora/shader/IShaderCompiler.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderTechnique.h>
#include <core/file/FileSystem.h>
#include <gtest/gtest.h>
#include <particle/ParticleCompiler.h>
#include <particle/ParticleSystemDesc.h>
#include <particle/render/ParticleRenderFeature.h>
#include <particle/render/ParticleRenderPayload.h>

#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <span>

using namespace sky;
using namespace sky::particle;
using namespace sky::aurora;

namespace {
    class Images final : public ISceneResourceSource {
    public:
        SceneResourceResult ResolveMesh(const Uuid &, const Uuid &, RendererInfo) override
        {
            return {};
        }
        SceneImageResult ResolveImage(const Uuid &id, RendererInfo info, SceneImageUsage usage) override
        {
            EXPECT_EQ(usage, SceneImageUsage::MATERIAL);
            if (fail)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Injected image failure"};
            if (pending)
                return {};
            auto payload            = std::make_shared<RenderResourcePayload>();
            payload->resource       = {id, revision, 3, info.deviceEpoch};
            payload->format         = Name("material-image");
            payload->metadata.image = {1, 1, 1, 1, RenderImageFormat::RGBA8_UNORM};
            payload->bytes          = {255, 255, 255, 255};
            return std::shared_ptr<const RenderResourcePayload>(std::move(payload));
        }
        uint64_t revision = 1u;
        bool     pending  = false;
        bool     fail     = false;
    };

    std::shared_ptr<ParticleRenderFrame> Frame(Uuid world, Uuid texture, float x)
    {
        auto frame      = std::make_shared<ParticleRenderFrame>();
        frame->world    = world;
        frame->revision = 1u;
        CpuParticleSimFrame cpu;
        cpu.instanceId = Uuid::Create();
        ParticleState p;
        p.position.x = x;
        cpu.states.push_back(p);
        CompiledRenderer r;
        r.type    = ParticleRendererType::SPRITE;
        r.blend   = ParticleBlendMode::ALPHA;
        r.texture = texture;
        GpuSpriteRenderParams sp;
        AppendGpuParamBlock(r.paramBlock, sp);
        cpu.renderers.push_back(std::move(r));
        frame->cpuFrames.push_back(std::move(cpu));
        return frame;
    }
} // namespace

TEST(ParticleRender, FreezesPerWorldDataAndExactTextureVersionsInEachPacket)
{
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 1});
    auto                 images = std::make_shared<Images>();
    const auto           worldA = Uuid::Create(), worldB = Uuid::Create(), textureA = Uuid::Create(), textureB = Uuid::Create();
    EXPECT_FALSE(source.GetCapabilities().SupportsGpuParticles());
    source.Submit(Frame(worldA, textureA, 1.f));
    source.Submit(Frame(worldB, textureB, 2.f));
    const std::array<SceneExtensionSourceView, 2> views{{{worldA, {0, 1}, {1, 0, 0}}, {worldB, {1, 1}, {2, 0, 0}}}};
    SceneExtensionSourceContext                   context{{1, 1}, 1, {API::VULKAN, 1}, images, views, {.sources = std::make_shared<ShaderFileSystem>()}};
    FramePacket                                   first;
    ASSERT_FALSE(source.Append(first, context));
    EXPECT_TRUE(source.GetCapabilities().SupportsGpuParticles());
    ASSERT_EQ(first.extensions.size(), 2u);
    EXPECT_EQ(first.extensions[0].outputs.front(), views[0].output);
    EXPECT_EQ(first.extensions[1].resources.front().product, textureB);
    const auto bytes = first.extensions[0].bytes;
    source.Submit(Frame(worldA, textureA, 20.f));
    images->revision = 2u;
    FramePacket second;
    ASSERT_FALSE(source.Append(second, context));
    ASSERT_EQ(second.extensions.size(), 2u);
    EXPECT_TRUE(second.featureCommands.empty());
    EXPECT_EQ(first.extensions[0].bytes, bytes);
    EXPECT_NE(second.extensions[0].bytes, bytes);
    EXPECT_EQ(first.extensions[0].resources.front().revision, 1u);
    EXPECT_EQ(second.extensions[0].resources.front().revision, 2u);
    EXPECT_EQ(second.releasedResources.size(), 2u);
    ParticleViewInfo view;
    ASSERT_TRUE(source.GetView(worldA, view));
    EXPECT_FLOAT_EQ(view.position.x, 1.f);
    ASSERT_TRUE(source.GetView(worldB, view));
    EXPECT_FLOAT_EQ(view.position.x, 2.f);
    source.RemoveWorld(worldA);
    FramePacket removed;
    ASSERT_FALSE(source.Append(removed, context));
    ASSERT_EQ(removed.extensions.size(), 1u);
    EXPECT_EQ(removed.extensions[0].outputs.front(), views[1].output);
    ASSERT_EQ(removed.releasedResources.size(), 1u);
    EXPECT_EQ(removed.releasedResources[0].product, textureA);
}

TEST(ParticleRender, HostShaderContextIsRequiredAndOwnedByEachRegisteredFeature)
{
    ParticleRenderSource        source({BuiltinRenderFeatureIndex::PARTICLE, 1});
    SceneExtensionSourceContext context{{BuiltinRenderFeatureIndex::EDITOR_SCENE, 1}, 1, {API::VULKAN, 1}};
    FramePacket                 first;
    EXPECT_TRUE(source.Append(first, context));
    EXPECT_TRUE(first.featureCommands.empty());
    context.shaders.sources                  = std::make_shared<ShaderFileSystem>();
    std::weak_ptr<ShaderFileSystem> previous = context.shaders.sources;
    ASSERT_FALSE(source.Append(first, context));
    ASSERT_EQ(first.featureCommands.size(), 1u);
    const auto *oldFeature   = std::get<RegisterSceneExtension>(first.featureCommands.front()).extension.get();
    context.shaders.products = FileSystemPtr(new ShaderFileSystem());
    FramePacket changedProducts;
    EXPECT_TRUE(source.Append(changedProducts, context));
    EXPECT_TRUE(changedProducts.featureCommands.empty());
    context.shaders.products.Reset(nullptr);
    context.shaders.sources = std::make_shared<ShaderFileSystem>();
    FramePacket rejected;
    EXPECT_TRUE(source.Append(rejected, context));
    EXPECT_TRUE(rejected.featureCommands.empty());
    ++context.hostEpoch;
    FramePacket restarted;
    ASSERT_FALSE(source.Append(restarted, context));
    ASSERT_EQ(restarted.featureCommands.size(), 1u);
    EXPECT_NE(std::get<RegisterSceneExtension>(restarted.featureCommands.front()).extension.get(), oldFeature);
    EXPECT_FALSE(previous.expired());
    first.featureCommands.clear();
    EXPECT_TRUE(previous.expired());
}

TEST(ParticleRender, OmitsPendingTexturesAndPublishesUntexturedFallbackOnce)
{
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 1});
    auto                 images = std::make_shared<Images>();
    images->pending             = true;
    const auto world            = Uuid::Create();
    source.Submit(Frame(world, Uuid::Create(), 1.f));
    const std::array<SceneExtensionSourceView, 1> views{{{world, {0, 1}, {}}}};
    SceneExtensionSourceContext                   context{{1, 1}, 1, {API::VULKAN, 1}, images, views, {.sources = std::make_shared<ShaderFileSystem>()}};
    FramePacket                                   pending;
    ASSERT_FALSE(source.Append(pending, context));
    EXPECT_TRUE(pending.extensions.empty());
    EXPECT_TRUE(pending.commands.empty());
    source.Submit(Frame(world, {}, 1.f));
    FramePacket white;
    ASSERT_FALSE(source.Append(white, context));
    ASSERT_EQ(white.extensions.size(), 1u);
    EXPECT_EQ(white.commands.size(), 1u);
    FramePacket unchanged;
    ASSERT_FALSE(source.Append(unchanged, context));
    EXPECT_TRUE(unchanged.commands.empty());
    EXPECT_TRUE(unchanged.releasedResources.empty());
    EXPECT_EQ(unchanged.extensions[0].resources, white.extensions[0].resources);
}

TEST(ParticleRender, EncodesAndValidatesMixedCpuAndGpuPayloads)
{
    ParticleRenderFeature                      feature;
    const auto                                 texture = Uuid::Create();
    const auto                                 frame   = Frame(Uuid::Create(), texture, 1.f);
    const std::array<ParticleRenderTexture, 1> textures{{{texture, {texture, 1, 3, 1}}}};

    // Also attach a compiled GPU emitter frame with inline program bytes and dynamic arena.
    ParticleSystemDesc desc;
    auto               gpuEm = MakeParticleEmitterPreset(ParticlePresetKind::SPARKS, Name("gpu_sparks"));
    gpuEm.simTarget          = ParticleSimTarget::GPU;
    std::get<SpriteRendererConfig>(gpuEm.renderers.front().payload).texture = texture;
    desc.emitters.push_back(std::move(gpuEm));
    const auto compiled = CompileParticleSystem(desc);
    ASSERT_TRUE(compiled.succeeded);

    GpuParticleSimFrame gpu;
    gpu.instanceId        = Uuid::Create();
    gpu.worldRevision     = 7u;
    gpu.programHash       = compiled.system.emitters[0].hash;
    gpu.program           = std::make_shared<CompiledEmitterProgram>(compiled.system.emitters[0]);
    gpu.frameHeader.capacity = compiled.system.emitters[0].capacity;
    gpu.frameHeader.spawnCount = 12u;
    gpu.dynamicArena      = {{1.f, 2.f, 3.f, 4.f}};
    gpu.resetRequested    = true;
    gpu.simulateThisFrame = true;
    gpu.renderers         = compiled.system.emitters[0].renderers;
    frame->gpuFrames.push_back(gpu);

    auto encoded = EncodeParticleRenderFrame(*frame, {0, 1}, textures);
    ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
    auto payload = std::get<FrameExtensionPayload>(encoded);
    EXPECT_FALSE(feature.Validate(payload));

    ParticleRenderPayloadReader reader(std::as_bytes(std::span{payload.bytes}));
    EXPECT_EQ(reader.CpuCount(), 1u);
    EXPECT_EQ(reader.GpuCount(), 1u);
    DecodedCpuEmitterRecord cpuOut;
    ASSERT_TRUE(reader.NextCpu(cpuOut));
    EXPECT_EQ(cpuOut.stateCount, 1u);
    ASSERT_EQ(cpuOut.renderers.size(), 1u);
    EXPECT_FALSE(reader.NextCpu(cpuOut));

    DecodedGpuEmitterRecord gpuOut;
    ASSERT_TRUE(reader.NextGpu(gpuOut));
    EXPECT_EQ(gpuOut.instanceId, gpu.instanceId);
    EXPECT_EQ(gpuOut.programHash, gpu.programHash);
    EXPECT_TRUE(gpuOut.resetRequested);
    EXPECT_TRUE(gpuOut.program.present);
    EXPECT_EQ(gpuOut.program.capacity, compiled.system.emitters[0].capacity);
    EXPECT_EQ(gpuOut.dynamicArenaBytes.size(), sizeof(Vector4));
    EXPECT_FALSE(reader.NextGpu(gpuOut));

    // Truncated payload must be rejected.
    payload.bytes.pop_back();
    EXPECT_TRUE(feature.Validate(payload));

#if defined(SKY_DEVELOP) && SKY_DEVELOP
    frame->cpuFrames[0].states[0].position.x = std::numeric_limits<float>::infinity();
    EXPECT_TRUE(std::holds_alternative<RendererError>(EncodeParticleRenderFrame(*frame, {0, 1}, textures)));
#endif
}

TEST(ParticleRender, EncodesRibbonRendererAndCoalescesGpuBurstsWithoutResetReplay)
{
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 1});
    const auto           world = Uuid::Create();
    const auto           tex   = Uuid::Create();
    auto                 images = std::make_shared<Images>();
    const std::array<SceneExtensionSourceView, 1> views{{{world, {0, 1}, {}}}};
    SceneExtensionSourceContext                   context{{1, 1}, 1, {API::VULKAN, 1}, images, views, {.sources = std::make_shared<ShaderFileSystem>()}};

    ParticleSystemDesc desc;
    auto               gpuEm = MakeParticleEmitterPreset(ParticlePresetKind::SPARKS, Name("gpu_burst"));
    gpuEm.simTarget          = ParticleSimTarget::GPU;
    std::get<SpriteRendererConfig>(gpuEm.renderers.front().payload).texture = tex;
    desc.emitters.push_back(std::move(gpuEm));
    const auto compiled = CompileParticleSystem(desc);
    ASSERT_TRUE(compiled.succeeded);

    const auto gpuInstId = Uuid::Create();
    auto       makeGpuFrame = [&](uint64_t rev, uint32_t spawnCount, float dt, bool reset) {
        auto frame      = Frame(world, tex, 1.f);
        frame->revision = rev;
        // Also attach a Ribbon renderer to the CPU frame to verify Ribbon encode/decode.
        CompiledRenderer rib;
        rib.type    = ParticleRendererType::RIBBON;
        rib.blend   = ParticleBlendMode::ADDITIVE;
        rib.texture = tex;
        GpuRibbonRenderParams rp{{0.2f, 4.f, 1.f, 0.f}};
        AppendGpuParamBlock(rib.paramBlock, rp);
        frame->cpuFrames.front().renderers.push_back(std::move(rib));

        GpuParticleSimFrame gpu;
        gpu.instanceId                  = gpuInstId;
        gpu.worldRevision               = rev;
        gpu.programHash                 = compiled.system.emitters[0].hash;
        gpu.program                     = std::make_shared<CompiledEmitterProgram>(compiled.system.emitters[0]);
        gpu.frameHeader.capacity        = compiled.system.emitters[0].capacity;
        gpu.frameHeader.spawnCount      = spawnCount;
        gpu.frameHeader.emitterVelocityDt.w = dt;
        gpu.resetRequested              = reset;
        gpu.simulateThisFrame           = true;
        gpu.renderers                   = compiled.system.emitters[0].renderers;
        frame->gpuFrames.push_back(std::move(gpu));
        return frame;
    };

    // Submit 2 world ticks before a single render Append -> bursts & dt coalesce.
    source.Submit(makeGpuFrame(1u, 15u, 0.016f, true));
    source.Submit(makeGpuFrame(2u, 25u, 0.016f, false));

    FramePacket pkt1;
    ASSERT_FALSE(source.Append(pkt1, context));
    ASSERT_EQ(pkt1.extensions.size(), 1u);
    {
        ParticleRenderPayloadReader reader(std::as_bytes(std::span{pkt1.extensions[0].bytes}));
        DecodedCpuEmitterRecord     cpu;
        ASSERT_TRUE(reader.NextCpu(cpu));
        ASSERT_EQ(cpu.renderers.size(), 2u);
        EXPECT_EQ(cpu.renderers[1].type, ParticleRendererType::RIBBON);
        DecodedGpuEmitterRecord gpu;
        ASSERT_TRUE(reader.NextGpu(gpu));
        EXPECT_TRUE(gpu.resetRequested);
        EXPECT_TRUE(gpu.simulateThisFrame);
        EXPECT_EQ(gpu.frameHeader.spawnCount, 40u);
        EXPECT_NEAR(gpu.frameHeader.emitterVelocityDt.w, 0.032f, 1e-5f);
    }

    // Re-Appending without a new Submit (paused world) must NOT replay resetRequested or spawnCount.
    FramePacket pkt2;
    ASSERT_FALSE(source.Append(pkt2, context));
    ASSERT_EQ(pkt2.extensions.size(), 1u);
    {
        ParticleRenderPayloadReader reader(std::as_bytes(std::span{pkt2.extensions[0].bytes}));
        DecodedCpuEmitterRecord     cpu;
        ASSERT_TRUE(reader.NextCpu(cpu));
        DecodedGpuEmitterRecord gpu;
        ASSERT_TRUE(reader.NextGpu(gpu));
        EXPECT_FALSE(gpu.resetRequested);
        EXPECT_FALSE(gpu.simulateThisFrame);
        EXPECT_EQ(gpu.frameHeader.spawnCount, 0u);
        EXPECT_FLOAT_EQ(gpu.frameHeader.emitterVelocityDt.w, 0.f);
    }
}

TEST(ParticleRender, FailedAppendPreservesPacketAndCanRetryRegistration)
{
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 1});
    auto                 images = std::make_shared<Images>();
    images->fail                = true;
    const auto world            = Uuid::Create();
    source.Submit(Frame(world, Uuid::Create(), 1.f));
    const std::array<SceneExtensionSourceView, 1> views{{{world, {0, 1}, {}}}};
    SceneExtensionSourceContext                   context{{1, 1}, 1, {API::VULKAN, 1}, images, views, {.sources = std::make_shared<ShaderFileSystem>()}};
    FramePacket                                   packet;
    packet.extensions.push_back({Name("existing"), {5}, {}, {}});
    ASSERT_TRUE(source.Append(packet, context));
    EXPECT_EQ(packet.extensions.size(), 1u);
    EXPECT_TRUE(packet.commands.empty());
    EXPECT_TRUE(packet.featureCommands.empty());
    ParticleViewInfo view;
    EXPECT_FALSE(source.GetView(world, view));
    images->fail = false;
    ASSERT_FALSE(source.Append(packet, context));
    EXPECT_EQ(packet.featureCommands.size(), 1u);
    EXPECT_EQ(packet.commands.size(), 1u);
    EXPECT_EQ(packet.extensions.size(), 2u);
    context.renderer.deviceEpoch = 2u;
    FramePacket restarted;
    ASSERT_FALSE(source.Append(restarted, context));
    EXPECT_EQ(restarted.featureCommands.size(), 1u);
    EXPECT_EQ(restarted.commands.size(), 1u);
    EXPECT_TRUE(restarted.releasedResources.empty());
}

TEST(ParticleRender, ModuleRetirementRequestsHostFlush)
{
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 42});
    auto                 images = std::make_shared<Images>();
    const auto           world  = Uuid::Create();
    source.Submit(Frame(world, {}, 1.f));
    const std::array<SceneExtensionSourceView, 1> views{{{world, {0, 1}, {}}}};
    SceneExtensionSourceContext                   context{{1, 1}, 1, {API::VULKAN, 1}, images, views, {.sources = std::make_shared<ShaderFileSystem>()}};
    FramePacket                                   packet;
    ASSERT_FALSE(source.Append(packet, context));
    std::vector<SceneExtensionRetirement> pending;
    SceneExtensionRetirementQueue::Get()->Drain(pending);
    pending.clear();
    source.RequestRetire();
    EXPECT_FALSE(source.GetCapabilities().SupportsGpuParticles());
    SceneExtensionRetirementQueue::Get()->Drain(pending);
    ASSERT_EQ(pending.size(), 1u);
    EXPECT_EQ(pending[0].extension, (RenderFeatureId{BuiltinRenderFeatureIndex::PARTICLE, 42}));
    EXPECT_EQ(pending[0].scene, (RenderFeatureId{BuiltinRenderFeatureIndex::EDITOR_SCENE, 1}));
}

TEST(ParticleRender, ViewIdentitiesFilterScopedEmittersAndChangeOnSessionReplacement)
{
    ParticleRenderSource                  source({BuiltinRenderFeatureIndex::PARTICLE, 1});
    const auto                            world = Uuid::Create();
    std::vector<SceneExtensionSourceView> views{{world, {0, 1}, {}}, {world, {1, 1}, {100, 0, 0}}};
    SceneExtensionSourceContext           context{{1, 1}, 1, {API::VULKAN, 1}, {}, views, {.sources = std::make_shared<ShaderFileSystem>()}};
    FramePacket                           first;
    ASSERT_FALSE(source.Append(first, context));
    const auto identities = source.GetViews(world);
    ASSERT_EQ(identities.size(), 2u);
    EXPECT_NE(identities[0].id, identities[1].id);
    auto frame                    = Frame(world, {}, 1.f);
    frame->cpuFrames.front().view = identities[0].id;
    auto other                    = frame->cpuFrames.front();
    other.view                    = identities[1].id;
    other.states.push_back(other.states.front());
    frame->cpuFrames.push_back(other);
    source.Submit(frame);
    FramePacket packet;
    ASSERT_FALSE(source.Append(packet, context));
    ASSERT_EQ(packet.extensions.size(), 2u);
    for (size_t i = 0; i < 2; ++i) {
        ParticleRenderPayloadReader reader(std::as_bytes(std::span{packet.extensions[i].bytes}));
        DecodedCpuEmitterRecord     emitter;
        ASSERT_TRUE(reader.NextCpu(emitter));
        EXPECT_EQ(emitter.stateCount, i + 1u);
        EXPECT_FALSE(reader.NextCpu(emitter));
    }
    EXPECT_EQ(source.GetViews(world)[0].id, identities[0].id);
    source.RemoveWorld(world);
    EXPECT_EQ(source.GetViews(world)[0].id, identities[0].id);
    ++context.hostEpoch;
    source.Submit(frame);
    FramePacket restarted;
    ASSERT_FALSE(source.Append(restarted, context));
    EXPECT_NE(source.GetViews(world)[0].id, identities[0].id);
    EXPECT_TRUE(restarted.extensions.empty());
    views.resize(1);
    context.views = views;
    FramePacket removed;
    ASSERT_FALSE(source.Append(removed, context));
    EXPECT_EQ(source.GetViews(world).size(), 1u);
}

TEST(ParticleRender, PublishedViewLimitRejectsWithoutReplacingValidViews)
{
    ParticleRenderSource                  source({BuiltinRenderFeatureIndex::PARTICLE, 1});
    const auto                            world = Uuid::Create();
    std::vector<SceneExtensionSourceView> views;
    for (uint32_t index = 0; index < MAX_PARTICLE_VIEWS_PER_WORLD; ++index)
        views.push_back({world, {index, 1}, {}});
    SceneExtensionSourceContext context{{1, 1}, 1, {API::VULKAN, 1}, {}, views, {.sources = std::make_shared<ShaderFileSystem>()}};
    FramePacket                 accepted;
    ASSERT_FALSE(source.Append(accepted, context));
    const auto identities = source.GetViews(world);
    ASSERT_EQ(identities.size(), MAX_PARTICLE_VIEWS_PER_WORLD);
    views.push_back({world, {MAX_PARTICLE_VIEWS_PER_WORLD, 1}, {}});
    context.views = views;
    FramePacket rejected;
    EXPECT_TRUE(source.Append(rejected, context));
    EXPECT_TRUE(rejected.extensions.empty());
    const auto preserved = source.GetViews(world);
    ASSERT_EQ(preserved.size(), identities.size());
    for (size_t index = 0; index < identities.size(); ++index)
        EXPECT_EQ(preserved[index].id, identities[index].id);
}

#ifdef PARTICLE_TEST_BUNDLE
TEST(ParticleShaders, CompilesUnifiedRenderAndGpuComputeShadersForAllBackends)
{
    ShaderCompilerSlang compiler;
    IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    struct RestoreCompiler {
        IShaderCompiler *prev;
        ~RestoreCompiler() { ShaderCompilerFactory::Get().Register(prev); }
    } restore{previous};

    NativeFileSystem bundle{FilePath(PARTICLE_TEST_BUNDLE)};
    const std::vector<API> backends = {
        API::VULKAN,
        API::METAL,
#if defined(_WIN32)
        API::DX12,
#endif
    };
    for (const API backend : backends) {
        SCOPED_TRACE(static_cast<uint32_t>(backend));
        auto loaded = LoadShaderResources(bundle, backend, ShaderResourceMode::DEVELOPMENT);
        ASSERT_TRUE(std::holds_alternative<ShaderResources>(loaded)) << std::get<std::string>(loaded);
        const auto &resources = std::get<ShaderResources>(loaded);

        for (const char *shaderPath : {"particle/ParticleSpriteRender.slang", "particle/ParticleRibbonRender.slang"}) {
            for (const char *frag : {"FSMain", "FSReactive"}) {
                SCOPED_TRACE(std::string(shaderPath) + "::" + frag);
                ShaderTechnique tech;
                tech.vertex   = {.relativePath = shaderPath, .entry = "VSMain"};
                tech.fragment = {.relativePath = shaderPath, .entry = frag};
                auto compiled = CompileShaderTechnique(resources, backend, tech);
                ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled)) << std::get<RendererError>(compiled).message;
                const auto &prog = std::get<RenderTechniqueData>(compiled);
                EXPECT_TRUE(prog.vertex && prog.fragment);
            }
        }

        const std::pair<const char *, const char *> computeEntries[] = {
            {"particle/ParticleInitFreeList.slang", "CSMain"},
            {"particle/ParticleSpawn.slang", "CSMain"},
            {"particle/ParticlePrepareArgs.slang", "CSPrepareSim"},
            {"particle/ParticlePrepareArgs.slang", "CSBuildDraw"},
            {"particle/ParticleSimulate.slang", "CSMain"},
        };
        for (const auto &[path, entry] : computeEntries) {
            SCOPED_TRACE(std::string(path) + "::" + entry);
            ShaderTechnique tech;
            tech.compute  = {.relativePath = path, .entry = entry};
            auto compiled = CompileShaderTechnique(resources, backend, tech);
            ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled)) << std::get<RendererError>(compiled).message;
            EXPECT_TRUE(std::get<RenderTechniqueData>(compiled).compute);
        }
    }
}
#endif
