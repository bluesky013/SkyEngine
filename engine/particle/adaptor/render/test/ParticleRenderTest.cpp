#include <aurora/adaptor/renderer/RenderSceneBridge.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <core/file/FileSystem.h>
#include <gtest/gtest.h>
#include <particle/render/ParticleRenderFeature.h>
#include <particle/render/ParticleRenderPayload.h>

#include "SceneExtensionTestSupport.h"

#include <array>
#include <cstring>
#include <limits>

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
        uint64_t revision = 1;
        bool     pending  = false;
        bool     fail     = false;
    };
    std::shared_ptr<ParticleRenderFrame> Frame(Uuid world, Uuid texture, float x)
    {
        auto frame   = std::make_shared<ParticleRenderFrame>();
        frame->world = world;
        ParticleRenderEmitter emitter;
        emitter.texture = texture;
        ParticleRenderInstance particle;
        particle.position.x = x;
        emitter.instances.push_back(particle);
        frame->emitters.push_back(std::move(emitter));
        return frame;
    }
} // namespace

TEST(ParticleRender, FreezesPerWorldDataAndExactTextureVersionsInEachPacket)
{
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 1});
    auto                 images = std::make_shared<Images>();
    const auto           worldA = Uuid::Create(), worldB = Uuid::Create(), textureA = Uuid::Create(), textureB = Uuid::Create();
    source.Submit(Frame(worldA, textureA, 1.f));
    source.Submit(Frame(worldB, textureB, 2.f));
    const std::array<SceneExtensionSourceView, 2> views{{{worldA, {0, 1}, {1, 0, 0}}, {worldB, {1, 1}, {2, 0, 0}}}};
    SceneExtensionSourceContext                   context{{1, 1}, 1, {API::VULKAN, 1}, images, views, {.sources = std::make_shared<ShaderFileSystem>()}};
    FramePacket                                   first;
    ASSERT_FALSE(source.Append(first, context));
    ASSERT_EQ(first.extensions.size(), 2u);
    EXPECT_EQ(first.extensions[0].outputs.front(), views[0].output);
    EXPECT_EQ(first.extensions[1].resources.front().product, textureB);
    const auto bytes = first.extensions[0].bytes;
    source.Submit(Frame(worldA, textureA, 20.f));
    images->revision = 2;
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

TEST(ParticleRender, RejectsMalformedPayloadsAndExclusiveBlendBoundary)
{
    ParticleRenderFeature                      feature;
    const auto                                 texture = Uuid::Create();
    const auto                                 frame   = Frame(Uuid::Create(), texture, 1.f);
    const std::array<ParticleRenderTexture, 1> textures{{{texture, {texture, 1, 3, 1}}}};
    auto                                       encoded = EncodeParticleRenderFrame(*frame, {0, 1}, textures);
    ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
    auto payload = std::get<FrameExtensionPayload>(encoded);
    EXPECT_FALSE(feature.Validate(payload));
    payload.bytes.pop_back();
    EXPECT_TRUE(feature.Validate(payload));
    payload                 = std::get<FrameExtensionPayload>(encoded);
    const auto invalidBlend = static_cast<uint32_t>(ParticleBlendMode::END);
    std::memcpy(payload.bytes.data() + sizeof(uint32_t) * 2, &invalidBlend, sizeof(invalidBlend));
    EXPECT_TRUE(feature.Validate(payload));
#if SKY_DEVELOP
    frame->emitters[0].instances[0].position.x = std::numeric_limits<float>::infinity();
    EXPECT_TRUE(std::holds_alternative<RendererError>(EncodeParticleRenderFrame(*frame, {0, 1}, textures)));
#endif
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
    context.renderer.deviceEpoch = 2;
    FramePacket restarted;
    ASSERT_FALSE(source.Append(restarted, context));
    EXPECT_EQ(restarted.featureCommands.size(), 1u);
    EXPECT_EQ(restarted.commands.size(), 1u);
    EXPECT_TRUE(restarted.releasedResources.empty());
}

TEST(ParticleRender, ModuleRetirementRequestsHostFlush)
{
    aurora::test::SceneExtensionRetirementScope scope;
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 42});
    auto                 images = std::make_shared<Images>();
    const auto           world  = Uuid::Create();
    source.Submit(Frame(world, {}, 1.f));
    const std::array<SceneExtensionSourceView, 1> views{{{world, {0, 1}, {}}}};
    SceneExtensionSourceContext                   context{{1, 1}, 1, {API::VULKAN, 1}, images, views, {.sources = std::make_shared<ShaderFileSystem>()}};
    FramePacket                                   packet;
    ASSERT_FALSE(source.Append(packet, context));
    std::vector<SceneExtensionRetirement> pending;
    source.RequestRetire();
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
    auto frame                   = Frame(world, {}, 1.f);
    frame->emitters.front().view = identities[0].id;
    auto other                   = frame->emitters.front();
    other.view                   = identities[1].id;
    other.instances.push_back(other.instances.front());
    frame->emitters.push_back(other);
    source.Submit(frame);
    FramePacket packet;
    ASSERT_FALSE(source.Append(packet, context));
    ASSERT_EQ(packet.extensions.size(), 2u);
    for (size_t i = 0; i < 2; ++i) {
        ParticleRenderPayloadReader  reader(std::as_bytes(std::span{packet.extensions[i].bytes}));
        ParticleRenderPayloadEmitter emitter;
        ASSERT_TRUE(reader.Next(emitter));
        EXPECT_EQ(emitter.count, i + 1);
        EXPECT_FALSE(reader.Next(emitter));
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

TEST(ParticleRender, RequestRetireIsIdempotentCapturesEpochsAndDefersWhileRetiring)
{
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 7});
    aurora::test::ExpectSceneExtensionRetirementContract(source, BuiltinRenderFeatureIndex::PARTICLE, 4, 9);
}

TEST(ParticleRender, ProductsShaderModeWorksWithoutSourceBundle)
{
    ParticleRenderSource source({BuiltinRenderFeatureIndex::PARTICLE, 8});
    aurora::test::ExpectProductsModeWithoutSourceBundle(source);
}

TEST(ParticleRender, ValidateRejectsNonFiniteInstanceData)
{
    ParticleRenderSource        source({BuiltinRenderFeatureIndex::PARTICLE, 8});
    SceneExtensionSourceContext context{{BuiltinRenderFeatureIndex::EDITOR_SCENE, 1}, 1, {API::VULKAN, 1}, {}, {}, {}};
    context.shaders.mode = ShaderResourceMode::PRODUCTS;
    context.shaders.products = new NativeFileSystem(".");
    FramePacket ready;
    ASSERT_FALSE(source.Append(ready, context));

    // Feature::Validate must reject untrusted wire payloads with non-finite instance data.
    ParticleRenderFeature feature(context.shaders);
    auto                  frame = std::make_shared<ParticleRenderFrame>();
    frame->world                = Uuid::Create();
    ParticleRenderEmitter emitter;
    emitter.type    = ParticleRendererType::SPRITE;
    emitter.texture = Uuid::Create();
    ParticleRenderInstance inst;
    inst.position = {1.f, 2.f, 3.f};
    emitter.instances.push_back(inst);
    frame->emitters.push_back(emitter);
    const std::array<ParticleRenderTexture, 1> textures{{{emitter.texture, {Uuid::Create(), 1, 3, 1}}}};
    auto                                       encoded = EncodeParticleRenderFrame(*frame, {0, 1}, textures);
    ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
    auto tampered = std::get<FrameExtensionPayload>(std::move(encoded));
    ASSERT_FALSE(feature.Validate(tampered).has_value());
    const float nanValue = std::numeric_limits<float>::quiet_NaN();
    ASSERT_GE(tampered.bytes.size(), 20u + sizeof(float));
    std::memcpy(tampered.bytes.data() + 20, &nanValue, sizeof(float));
    EXPECT_TRUE(feature.Validate(tampered).has_value());
}
