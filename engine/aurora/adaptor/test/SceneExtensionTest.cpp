#include <aurora/adaptor/renderer/SceneExtensionHost.h>
#include <aurora/adaptor/renderer/SceneExtensionRegistration.h>
#include <aurora/adaptor/renderer/SceneRenderExtensionSourceRegistry.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <core/name/Name.h>
#include <gtest/gtest.h>

#include "SceneExtensionTestSupport.h"

#include <array>
#include <memory>
#include <optional>
#include <vector>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::test;

namespace {

    struct DummyFeature final : ISceneRenderExtension {
        explicit DummyFeature(ShaderResources) {}
        Name GetName() const override
        {
            return Name("dummy");
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &) const override
        {
            return {};
        }
        FrameOperationResult Build(FrameGraphBuildContext &, const SceneRenderStageContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
    };

    struct RecordingSource final : ISceneRenderExtensionSource {
        bool                  appendCalled = false;
        RenderFeatureId       lastScene;
        uint64_t              lastHostEpoch = 0;
        std::vector<uint32_t> lastRetiring;

        std::optional<RendererError> Append(FramePacket &, const SceneExtensionSourceContext &context) override
        {
            appendCalled = true;
            lastScene    = context.scene;
            lastHostEpoch = context.hostEpoch;
            lastRetiring.assign(context.retiringExtensions.begin(), context.retiringExtensions.end());
            return {};
        }
    };

    class ScopedSource final {
    public:
        explicit ScopedSource(ISceneRenderExtensionSource &source) : source(source)
        {
            SceneRenderExtensionSourceRegistry::Get()->Register(source);
        }
        ~ScopedSource()
        {
            SceneRenderExtensionSourceRegistry::Get()->UnRegister(source);
        }

    private:
        ISceneRenderExtensionSource &source;
    };

    SceneExtensionSourceContext ReadyContext(RenderFeatureId scene, uint64_t hostEpoch, uint64_t deviceEpoch)
    {
        SceneExtensionSourceContext context{};
        context.scene                = scene;
        context.hostEpoch            = hostEpoch;
        context.renderer.deviceEpoch = deviceEpoch;
        context.shaders.sources      = std::make_shared<ShaderFileSystem>();
        return context;
    }

} // namespace

TEST(SceneExtensionHostTest, AppendsWithSessionContextAndTracksSessionRetirements)
{
    SceneExtensionRetirementScope scope;

    auto *sources = SceneRenderExtensionSourceRegistry::Get();
    RecordingSource source;
    ScopedSource    registration(source);
    EXPECT_FALSE(sources->Empty());

    const RenderFeatureId scene{BuiltinRenderFeatureIndex::EDITOR_SCENE, 1};
    const RenderFeatureId extension{BuiltinRenderFeatureIndex::WEATHER, 7};
    SceneExtensionHost    host;
    host.Begin(scene);

    FramePacket packet;
    ASSERT_FALSE(host.AppendSources(packet, {}, {}, {}, {}));
    ASSERT_TRUE(source.appendCalled);
    EXPECT_EQ(source.lastScene, scene);
    EXPECT_NE(source.lastHostEpoch, 0u);
    EXPECT_TRUE(source.lastRetiring.empty());

    SceneExtensionRetirementQueue::Get()->Request(extension, scene, source.lastHostEpoch, 11);
    host.DrainRetirements(packet, 11);
    ASSERT_EQ(packet.featureCommands.size(), 1u);
    const auto *retire = std::get_if<RetireSceneExtension>(&packet.featureCommands.front());
    ASSERT_NE(retire, nullptr);
    EXPECT_EQ(retire->id, extension);
    EXPECT_EQ(retire->scene, scene);

    FramePacket duringRetire;
    ASSERT_FALSE(host.AppendSources(duringRetire, {}, {}, {}, {}));
    ASSERT_EQ(source.lastRetiring.size(), 1u);
    EXPECT_EQ(source.lastRetiring.front(), extension.index);

    host.OnEvent(RenderFeatureRetired{extension});
    FramePacket afterRetire;
    ASSERT_FALSE(host.AppendSources(afterRetire, {}, {}, {}, {}));
    EXPECT_TRUE(source.lastRetiring.empty());

    SceneExtensionRetirementQueue::Get()->Request(extension, scene, source.lastHostEpoch, 12);
    FramePacket secondRetire;
    host.DrainRetirements(secondRetire, 12);
    ASSERT_EQ(secondRetire.featureCommands.size(), 1u);
    FramePacket beforeStop;
    ASSERT_FALSE(host.AppendSources(beforeStop, {}, {}, {}, {}));
    ASSERT_EQ(source.lastRetiring.size(), 1u);
    EXPECT_EQ(source.lastRetiring.front(), extension.index);
    host.OnEvent(RendererStopped{});
    FramePacket afterStop;
    ASSERT_FALSE(host.AppendSources(afterStop, {}, {}, {}, {}));
    EXPECT_TRUE(source.lastRetiring.empty());

    SceneExtensionRetirementQueue::Get()->Request(extension, scene, source.lastHostEpoch, 13);
    host.Reset(13);
    std::vector<SceneExtensionRetirement> leftover;
    SceneExtensionRetirementQueue::Get()->Drain(leftover);
    EXPECT_TRUE(leftover.empty());
    FramePacket afterReset;
    ASSERT_FALSE(host.AppendSources(afterReset, {}, {}, {}, {}));
    EXPECT_TRUE(source.lastRetiring.empty());
}

TEST(SceneExtensionRegistrationTest, CommitsOneSessionAndDefersRetiringFeatures)
{
    SceneExtensionRetirementScope scope;

    const RenderFeatureId scene{BuiltinRenderFeatureIndex::EDITOR_SCENE, 1};
    const RenderFeatureId extension{BuiltinRenderFeatureIndex::WEATHER, 7};
    const auto            context = ReadyContext(scene, 3, 5);

    SceneExtensionRegistration<DummyFeature> registration(extension);
    const auto invalidContext = SceneExtensionSourceContext{};
    ASSERT_TRUE(std::holds_alternative<RendererError>(registration.Prepare(invalidContext, "dummy")));

    auto prepared = registration.Prepare(context, "dummy");
    ASSERT_TRUE(std::holds_alternative<SceneExtensionRegistration<DummyFeature>::Prepared>(prepared));
    const auto &first = std::get<SceneExtensionRegistration<DummyFeature>::Prepared>(prepared);
    EXPECT_TRUE(first.newSession);
    EXPECT_FALSE(first.deferred);
    ASSERT_NE(first.feature, nullptr);

    FramePacket packet;
    registration.Commit(packet, context, first);
    ASSERT_EQ(packet.featureCommands.size(), 1u);
    const auto *registered = std::get_if<RegisterSceneExtension>(&packet.featureCommands.front());
    ASSERT_NE(registered, nullptr);
    EXPECT_EQ(registered->id, extension);
    EXPECT_EQ(registered->scene, scene);
    EXPECT_EQ(registered->extension.get(), first.feature.get());

    auto reused = registration.Prepare(context, "dummy");
    ASSERT_TRUE(std::holds_alternative<SceneExtensionRegistration<DummyFeature>::Prepared>(reused));
    const auto &second = std::get<SceneExtensionRegistration<DummyFeature>::Prepared>(reused);
    EXPECT_FALSE(second.newSession);
    EXPECT_EQ(second.feature, first.feature);

    auto changedShaders = context;
    changedShaders.shaders.sources = std::make_shared<ShaderFileSystem>();
    ASSERT_TRUE(std::holds_alternative<RendererError>(registration.Prepare(changedShaders, "dummy")));

    auto nextContext = ReadyContext(scene, 4, 5);
    std::array<uint32_t, 1> retiring{BuiltinRenderFeatureIndex::WEATHER};
    nextContext.retiringExtensions = retiring;
    auto deferred = registration.Prepare(nextContext, "dummy");
    ASSERT_TRUE(std::holds_alternative<SceneExtensionRegistration<DummyFeature>::Prepared>(deferred));
    EXPECT_TRUE(std::get<SceneExtensionRegistration<DummyFeature>::Prepared>(deferred).deferred);

    registration.RequestRetire();
    registration.RequestRetire();
    std::vector<SceneExtensionRetirement> retired;
    SceneExtensionRetirementQueue::Get()->Drain(retired);
    ASSERT_EQ(retired.size(), 1u);
    EXPECT_EQ(retired.front().extension, extension);
    EXPECT_EQ(retired.front().scene, scene);
    EXPECT_EQ(retired.front().hostEpoch, 3u);
    EXPECT_EQ(retired.front().deviceEpoch, 5u);
}
