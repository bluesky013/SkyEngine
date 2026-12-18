//
// Created on 2026/10/17.
//

#include "LauncherSceneTestHelper.h"
#include "RendererShutdown.h"
#include "ShaderArtifactTestHelper.h"
#include <algorithm>
#include <animation/IAnimationSkeletonSource.h>
#include <array>
#include <aurora/adaptor/AuroraModule.h>
#include <aurora/adaptor/components/CameraComponent.h>
#include <aurora/adaptor/components/PointLightComponent.h>
#include <aurora/adaptor/renderer/IRuntimeSceneSource.h>
#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <aurora/adaptor/renderer/RenderSceneBridge.h>
#include <aurora/adaptor/renderer/RenderSceneProxy.h>
#include <aurora/adaptor/renderer/RendererHost.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>
#include <aurora/adaptor/renderer/UiRenderFeature.h>
#include <aurora/shader/ShaderCacheStore.h>
#include "SceneExtensionTestSupport.h"
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <limits>
#include <framework/application/ModuleManager.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/window/NativeWindowManager.h>
#include <framework/world/IGameWorld.h>
#include <framework/world/World.h>
#include <fstream>
#include <gtest/gtest.h>
#include <span>
#include <string_view>
#include <type_traits>

using namespace sky;
using namespace sky::aurora;

static_assert(!std::is_base_of_v<IModule, AuroraModule>);
static_assert(std::is_base_of_v<IWindowEvent, AuroraModule>);
static_assert(std::is_base_of_v<ILauncherSceneSource, AuroraModule>);

namespace {
    struct HostTrace {
        uint32_t creates = 0, polls = 0, stops = 0, destroys = 0;
    };
    class HostRenderer final : public IRenderer {
    public:
        explicit HostRenderer(HostTrace &trace) : trace(trace)
        {
        }
        ~HostRenderer() override
        {
            EXPECT_EQ(state, RendererState::STOPPED);
            ++trace.destroys;
        }
        PacketSubmitResult TrySubmit(std::unique_ptr<FramePacket> &) override
        {
            return {};
        }
        size_t PollEvents(std::span<RendererEvent> events) override
        {
            if (state == RendererState::STOPPED) {
                ++terminalPolls;
                if (!events.empty() && !terminalEvents.empty()) {
                    events[0] = std::move(terminalEvents.front());
                    terminalEvents.pop_front();
                    return 1;
                }
                return 0;
            }
            if (!events.empty() && state == RendererState::STOPPING && ++trace.polls == 2) {
                state     = RendererState::STOPPED;
                events[0] = RendererStopped{};
                return 1;
            }
            return 0;
        }
        RendererState GetState() const override
        {
            return state;
        }
        RendererInfo GetInfo() const override
        {
            return {API::VULKAN, 1};
        }
        void RequestShutdown() override
        {
            ++trace.stops;
            if (state != RendererState::STOPPED)
                state = RendererState::STOPPING;
        }
        HostTrace                &trace;
        RendererState             state = RendererState::RUNNING;
        std::deque<RendererEvent> terminalEvents;
        uint32_t                  terminalPolls = 0;
    };
    class HostProvider final : public IRendererProvider {
    public:
        RendererCreateResult Create(const RendererInitInfo &info) override
        {
            ++trace.creates;
            configuration = info;
            if (fail)
                return RendererError{RendererErrorCode::OUT_OF_MEMORY, "injected creation failure"};
            return std::unique_ptr<IRenderer>(std::make_unique<HostRenderer>(trace));
        }
        HostTrace        trace;
        RendererInitInfo configuration;
        bool             fail = false;
    };
    class ExternalSkeletonSource final : public IAnimationSkeletonSource {
    public:
        AnimationSourceRequest<Skeleton> Request(const Uuid &) override
        {
            return {};
        }
    };
    class AuroraModuleLifecycleTest : public testing::Test {
    protected:
        void SetUp() override
        {
            ASSERT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
            ASSERT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
            ASSERT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
            ASSERT_EQ(Interface<ISystemNotify>::Get()->GetApi(), nullptr);
        }
        void TearDown() override
        {
            auto *service = Interface<IAnimationSkeletonSource>::Get();
            if (service->GetApi() == &skeleton)
                service->UnRegister();
            EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
            EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
        }

        ExternalSkeletonSource skeleton;
    };
} // namespace

TEST(RendererHostDrain, PausedNativePumpNeverWaitsForAnOSMessageToObserveCompletion)
{
    HostTrace                  trace;
    HostRenderer               renderer(trace);
    std::vector<EventPollMode> polls;
    sky::aurora::detail::DrainRenderer(renderer, [&](EventPollMode mode) {
        EXPECT_EQ(renderer.GetState(), RendererState::STOPPING);
        EXPECT_EQ(mode, EventPollMode::NON_BLOCKING);
        polls.push_back(mode);
    });
    EXPECT_EQ(renderer.GetState(), RendererState::STOPPED);
    EXPECT_EQ(trace.polls, 2U);
    EXPECT_EQ(trace.stops, 1U);
    ASSERT_EQ(polls.size(), 1U);
}

TEST(RendererHostDrain, AlreadyStoppedStillDrainsQueuedFailureAndStoppedEvents)
{
    HostTrace    trace;
    HostRenderer renderer(trace);
    renderer.state = RendererState::STOPPED;
    renderer.terminalEvents.push_back(RendererFailure{17, {RendererErrorCode::DEVICE_LOST, "injected stopped renderer failure"}});
    renderer.terminalEvents.push_back(RendererStopped{});
    sky::aurora::detail::DrainRenderer(renderer, [](EventPollMode) { ADD_FAILURE() << "terminal event drain must not pump native events"; });
    EXPECT_EQ(renderer.GetState(), RendererState::STOPPED);
    EXPECT_EQ(trace.stops, 1U);
    EXPECT_EQ(trace.polls, 0U);
    EXPECT_EQ(renderer.terminalPolls, 3U);
    EXPECT_TRUE(renderer.terminalEvents.empty());
}

TEST(RendererHost, PublishesOneOwnerAndDrainsBeforeUnregistering)
{
    HostProvider provider;
    RendererHost owner, duplicate;
    ASSERT_FALSE(owner.Init(provider, {}));
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), owner.Get());
    EXPECT_TRUE(duplicate.Init(provider, {}));
    EXPECT_EQ(provider.trace.creates, 1u);
    duplicate.Shutdown();
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), owner.Get());
    owner.Shutdown();
    EXPECT_EQ(provider.trace.polls, 2u);
    EXPECT_EQ(provider.trace.stops, 1u);
    EXPECT_EQ(provider.trace.destroys, 1u);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
    owner.Shutdown();
    EXPECT_EQ(provider.trace.stops, 1u);
}

TEST(RendererHost, FailedCreationLeavesNoPublishedOrPartiallyOwnedRenderer)
{
    HostProvider provider;
    provider.fail = true;
    RendererHost host;
    const auto   error = host.Init(provider, {});
    ASSERT_TRUE(error);
    EXPECT_EQ(error->code, RendererErrorCode::OUT_OF_MEMORY);
    EXPECT_EQ(host.Get(), nullptr);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
    host.Shutdown();
    EXPECT_EQ(provider.trace.stops, 0u);
    provider.fail = false;
    EXPECT_FALSE(host.Init(provider, {}));
}

TEST_F(AuroraModuleLifecycleTest, ProviderOnlyInitializesWithoutSkeletonOrModuleManager)
{
    auto           provider = std::make_unique<HostProvider>();
    const auto    *source   = provider.get();
    AuroraModule   module(std::move(provider), {});
    StartArguments arguments;
    arguments.args = {"AuroraModuleLifecycleTest", "--aurora-provider-only"};
    ASSERT_TRUE(module.Init(arguments));
    EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), source);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(source->trace.creates, 0u);
    module.Shutdown();
    EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
}

TEST_F(AuroraModuleLifecycleTest, RendererHostInitializesWithoutSkeletonOrModuleManager)
{
    auto         provider = std::make_unique<HostProvider>();
    const auto  *source   = provider.get();
    AuroraModule module(std::move(provider), {});
    ASSERT_TRUE(module.Init({}));
    EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), source);
    EXPECT_NE(Interface<IRenderer>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(source->trace.creates, 1u);
    module.Shutdown();
    EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
}

TEST_F(AuroraModuleLifecycleTest, DescriptorCapacityArgumentsReachProviderAndDefaultsRemainUnchanged)
{
    for (const bool configured : {true, false}) {
        auto           provider = std::make_unique<HostProvider>();
        const auto    *source   = provider.get();
        AuroraModule   module(std::move(provider), {});
        StartArguments arguments;
        if (configured)
            arguments.args = {"RendererCapacityTest",
                              "--aurora-resource-descriptors",
                              "4096",
                              "--aurora-sampler-descriptors",
                              "256",
                              "--aurora-descriptor-sets",
                              "2048"};
        ASSERT_TRUE(module.Init(arguments));
        EXPECT_EQ(source->configuration.resourceDescriptors, configured ? 4096u : 1024u);
        EXPECT_EQ(source->configuration.samplerDescriptors, configured ? 256u : 128u);
        EXPECT_EQ(source->configuration.descriptorSets, configured ? 2048u : 256u);
        module.Shutdown();
    }
}

TEST_F(AuroraModuleLifecycleTest, InvalidDescriptorCapacityArgumentsFailBeforeProviderCreation)
{
    for (const auto *flag : {"--aurora-resource-descriptors", "--aurora-sampler-descriptors", "--aurora-descriptor-sets"}) {
        for (const auto *value : {"0", "-1", "+1", "65537", "4294967296", "1.5", "8x", ""}) {
            auto           provider = std::make_unique<HostProvider>();
            const auto    *source   = provider.get();
            AuroraModule   module(std::move(provider), {});
            StartArguments arguments;
            arguments.args = {"RendererCapacityTest", flag, value};
            EXPECT_FALSE(module.Init(arguments)) << flag << '=' << value;
            EXPECT_EQ(source->trace.creates, 0u);
            EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
            EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
        }
        for (uint32_t invalid = 0; invalid < 3; ++invalid) {
            auto              provider = std::make_unique<HostProvider>();
            const auto       *source   = provider.get();
            AuroraModule      module(std::move(provider), {});
            StartArguments    arguments;
            const std::string combined = std::string(flag) + "=512";
            if (invalid == 0)
                arguments.args = {"RendererCapacityTest", flag};
            else if (invalid == 1)
                arguments.args = {"RendererCapacityTest", flag, "512", flag, "1024"};
            else
                arguments.args = {"RendererCapacityTest", combined.c_str()};
            EXPECT_FALSE(module.Init(arguments)) << flag << " invalid=" << invalid;
            EXPECT_EQ(source->trace.creates, 0u);
        }
    }
    for (const auto *value : {"1", "65536"}) {
        auto           provider = std::make_unique<HostProvider>();
        const auto    *source   = provider.get();
        AuroraModule   module(std::move(provider), {});
        StartArguments arguments;
        arguments.args = {
            "RendererCapacityTest", "--aurora-resource-descriptors", value, "--aurora-sampler-descriptors", value, "--aurora-descriptor-sets", value};
        ASSERT_TRUE(module.Init(arguments));
        EXPECT_EQ(source->trace.creates, 1u);
        EXPECT_EQ(source->configuration.resourceDescriptors, value[0] == '1' ? 1u : 65536u);
        EXPECT_EQ(source->configuration.samplerDescriptors, source->configuration.resourceDescriptors);
        EXPECT_EQ(source->configuration.descriptorSets, source->configuration.resourceDescriptors);
        module.Shutdown();
    }
}

TEST_F(AuroraModuleLifecycleTest, RendererHostPreservesExternalSkeletonSourceThroughShutdown)
{
    Interface<IAnimationSkeletonSource>::Get()->Register(skeleton);
    AuroraModule module(std::make_unique<HostProvider>(), {});
    ASSERT_TRUE(module.Init({}));
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), &skeleton);
    module.Shutdown();
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), &skeleton);
}

TEST_F(AuroraModuleLifecycleTest, FailedHostCreationPreservesExternalSkeletonSource)
{
    Interface<IAnimationSkeletonSource>::Get()->Register(skeleton);
    auto provider  = std::make_unique<HostProvider>();
    provider->fail = true;
    AuroraModule module(std::move(provider), {});
    EXPECT_FALSE(module.Init({}));
    EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), &skeleton);
    module.Shutdown();
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), &skeleton);
}

TEST(RenderSceneProxy, RetirementAcknowledgementGuardsReuseAndDoesNotBorrowSceneStorage)
{
    RenderSceneProxy scene;
    FramePacket      create, destroy, next;
    EXPECT_TRUE(scene.Create(create, {}));
    EXPECT_TRUE(create.commands.empty());
    ASSERT_FALSE(scene.Create(create, {4, 1}, {Name("main")}));
    EXPECT_EQ(scene.GetSceneId(), (SceneId{4, 1}));
    EXPECT_TRUE(scene.Create(next, {5, 1}));
    ASSERT_FALSE(scene.Destroy(destroy));
    EXPECT_TRUE(scene.IsRetiring());
    EXPECT_FALSE(scene.GetSceneId().IsValid());
    EXPECT_TRUE(scene.Destroy(destroy));
    EXPECT_EQ(destroy.commands.size(), 1u);
    scene.OnEvent(SceneDestroyed{{4, 2}});
    EXPECT_TRUE(scene.IsRetiring());
    scene.OnEvent(SceneDestroyed{{4, 1}});
    EXPECT_FALSE(scene.IsRetiring());
    ASSERT_FALSE(scene.Create(next, {4, 2}));
    EXPECT_EQ(std::get<CreateScene>(create.commands.front()).id, (SceneId{4, 1}));
    EXPECT_EQ(std::get<DestroyScene>(destroy.commands.front()).id, (SceneId{4, 1}));
    scene.OnRendererStopped();
    EXPECT_FALSE(scene.GetSceneId().IsValid());
}

namespace {
    struct LauncherTrace {
        std::vector<std::unique_ptr<FramePacket>> packets;
        std::vector<RendererEvent>                events;
        std::vector<RendererInitInfo>             creations;
        std::function<void()>                     stopping;
        bool                                      busy = false;
    };
    class LauncherRenderer final : public IRenderer {
    public:
        explicit LauncherRenderer(std::shared_ptr<LauncherTrace> trace) : trace(std::move(trace))
        {
        }
        PacketSubmitResult TrySubmit(std::unique_ptr<FramePacket> &packet) override
        {
            if (trace->busy)
                return {PacketSubmitStatus::BUSY};
            trace->packets.push_back(std::move(packet));
            return {PacketSubmitStatus::ACCEPTED};
        }
        size_t PollEvents(std::span<RendererEvent> output) override
        {
            const auto count = std::min(output.size(), trace->events.size());
            std::move(trace->events.begin(), trace->events.begin() + count, output.begin());
            trace->events.erase(trace->events.begin(), trace->events.begin() + count);
            return count;
        }
        RendererState GetState() const override
        {
            return state;
        }
        RendererInfo GetInfo() const override
        {
            return {API::VULKAN, 1};
        }
        void RequestShutdown() override
        {
            if (state == RendererState::STOPPED)
                return;
            if (trace->stopping)
                trace->stopping();
            state = RendererState::STOPPED;
        }

    private:
        std::shared_ptr<LauncherTrace> trace;
        RendererState                  state = RendererState::RUNNING;
    };
    class LauncherProvider final : public IRendererProvider {
    public:
        explicit LauncherProvider(std::shared_ptr<LauncherTrace> trace) : trace(std::move(trace))
        {
        }
        RendererCreateResult Create(const RendererInitInfo &info) override
        {
            trace->creations.push_back(info);
            return std::unique_ptr<IRenderer>(std::make_unique<LauncherRenderer>(trace));
        }

    private:
        std::shared_ptr<LauncherTrace> trace;
    };
    class LauncherWindow final : public NativeWindow {
    public:
        LauncherWindow()
        {
            SetID(712345);
            descriptor.width = descriptor.height = 64;
            NativeWindowManager::Get()->Register(this);
        }
        bool IsMainWindow() const override
        {
            return true;
        }
        std::shared_ptr<const void> RetainNativeHandle() const override
        {
            return surface;
        }
        void SetSurface(std::shared_ptr<const void> value)
        {
            surface   = std::move(value);
            winHandle = const_cast<void *>(surface.get());
            Event<IWindowEvent>::BroadCast(this, &IWindowEvent::OnSurfaceChanged, static_cast<const NativeWindow *>(this));
        }

    private:
        std::shared_ptr<const void> surface;
    };
    class PublishedGameWorld final : public IGameWorld {
    public:
        PublishedGameWorld()
        {
            Interface<IGameWorld>::Get()->Register(*this);
        }
        ~PublishedGameWorld() override
        {
            if (Interface<IGameWorld>::Get()->GetApi() == this)
                Interface<IGameWorld>::Get()->UnRegister();
        }
        World *GetWorld() const override
        {
            return world.Get();
        }
        WorldPtr world;
    };
    class LauncherSurfaceTest : public testing::Test, public ISystemNotify {
    protected:
        void SetUp() override
        {
            std::error_code error;
            root = std::filesystem::temp_directory_path(error) /
                   ("sky-launcher-surface-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            ASSERT_FALSE(error);
            std::filesystem::create_directories(root / "assets/shaders/fixture", error);
            ASSERT_FALSE(error);
            std::ofstream(root / "assets/shaders/shader-sources.json")
                << R"({"version":1,"modules":[{"owner":"fixture","dependencies":[],"includeRoots":[],"files":["fixture/Main.slang"]}]})";
            std::ofstream(root / "assets/shaders/fixture/Main.slang") << "[numthreads(1, 1, 1)] void main() {}";
            auto bundle   = FileSystemPtr(new NativeFileSystem(FilePath(root.string())));
            auto products = bundle->CreateSubSystem("products/shaders", true);
            ASSERT_TRUE(products);
            // SPIR-V 1.5 compute module: layout(local_size_x=1) in; void main() {}
            constexpr uint32_t spirv[] = {
                0x07230203, 0x00010500, 0x00000000, 0x00000005, 0x00000000, 0x00020011, 0x00000001, 0x0003000E, 0x00000000,
                0x00000001, 0x0005000F, 0x00000005, 0x00000001, 0x6E69616D, 0x00000000, 0x00060010, 0x00000001, 0x00000011,
                0x00000001, 0x00000001, 0x00000001, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00050036,
                0x00000002, 0x00000001, 0x00000000, 0x00000003, 0x000200F8, 0x00000004, 0x000100FD, 0x00010038,
            };
            ShaderReflection reflection;
            std::fill(std::begin(reflection.threadGroupSize), std::end(reflection.threadGroupSize), 1u);
            const auto native =
                test::MakeTestShaderArtifact(ShaderTarget::SPIRV, ShaderStageFlagBit::CS, {reinterpret_cast<const uint8_t *>(spirv), sizeof(spirv)},
                                             "main", std::move(reflection), "fixture/Main.slang");
            ASSERT_TRUE(native);
            ShaderCompileResult artifact;
            static_cast<ShaderStageArtifact &>(artifact) = *native;
            artifact.identity.schemaFp                   = HashSchema({});
            artifact.identity.variantHash                = HashShaderVariants({});
            std::string validation;
            ASSERT_TRUE(SealShaderArtifact(artifact, validation)) << validation;
            const auto &identity    = artifact.identity;
            const auto &environment = identity.environment;
            const char *platform    = nullptr;
            switch (environment.platform) {
            case ShaderPlatform::WINDOWS: platform = "windows"; break;
            case ShaderPlatform::MACOS: platform = "macos"; break;
            case ShaderPlatform::IOS: platform = "ios"; break;
            case ShaderPlatform::ANDROID_OS: platform = "android"; break;
            case ShaderPlatform::LINUX: platform = "linux"; break;
            case ShaderPlatform::HARMONYOS: platform = "harmonyos"; break;
            default: break;
            }
            ASSERT_NE(platform, nullptr);
            std::ofstream(root / "products/shaders/distribution.json")
                << R"({"formatVersion":2,"platform":")" << platform << R"(","targets":["vulkan"],"environments":{"vulkan":{"target":0,"platform":)"
                << static_cast<uint32_t>(environment.platform) << R"(,"codeFormat":)" << static_cast<uint32_t>(environment.codeFormat)
                << R"(,"profile":")" << environment.profile << R"(","minimumVersion":)" << environment.minimumVersion << R"(,"requiredCapabilities":)"
                << environment.requiredCapabilities << R"(,"matrixLayout":)" << static_cast<uint32_t>(environment.matrixLayout)
                << R"(,"options":[]}}})";
            ShaderCacheKey key;
            key.sourcePath  = identity.sourcePath;
            key.sourceEntry = identity.sourceEntry;
            key.sourceHash  = identity.sourceHash;
            key.variantHash = identity.variantHash;
            key.schemaFp    = identity.schemaFp;
            key.entryHash   = HashEntryName(identity.sourceEntry);
            key.target      = static_cast<uint32_t>(environment.target);
            key.stage       = static_cast<uint32_t>(identity.stage);
            key.environment = environment;
            key.producer    = identity.producer;
            key.toolchainFp = ShaderProducerFingerprint(identity.producer);
            ShaderBlobStore blobs(products.Get(), products.Get());
            ASSERT_TRUE(blobs.Store(key, artifact)) << blobs.LastError();
            ShaderCacheIndex index;
            ASSERT_TRUE(UpsertArtifact(index, key.sourcePath, {}, key.schemaFp, key, artifact, {}, &validation)) << validation;
            ASSERT_TRUE(SaveIndex(*products, "vulkan", index));
            ShaderCompileResult stored;
            ASSERT_TRUE(blobs.Load(key, stored)) << blobs.LastError();
            ASSERT_EQ(stored.artifactId, artifact.artifactId);
            Interface<ISystemNotify>::Get()->Register(*this);
            window.SetSurface(std::make_shared<int>(1));
            module = std::make_unique<AuroraModule>(std::make_unique<LauncherProvider>(trace), std::move(bundle));
            ASSERT_TRUE(module->Init({}));
            module->Start();
        }
        void TearDown() override
        {
            module.reset();
            Interface<ISystemNotify>::Get()->UnRegister();
            std::error_code error;
            std::filesystem::remove_all(root, error);
        }
        void SetExit() override
        {
            failed = true;
        }
        void *GetMainWindowHandle() const override
        {
            return window.GetNativeHandle();
        }
        template <typename T>
        std::vector<T> Commands() const
        {
            std::vector<T> result;
            for (const auto &packet : trace->packets)
                for (const auto &command : packet->commands)
                    if (const auto *value = std::get_if<T>(&command))
                        result.push_back(*value);
            return result;
        }
        LauncherSceneRegistration RegisterSource(test::LauncherSceneSession::AppendFunction append,
                                                 test::LauncherSceneSession::EventFunction  event = {})
        {
            const auto  result = module->RegisterSceneSession(std::make_shared<test::LauncherSceneSession>(std::move(append), std::move(event)));
            const auto *registration = std::get_if<LauncherSceneRegistration>(&result);
            EXPECT_NE(registration, nullptr);
            return registration ? *registration : LauncherSceneRegistration{};
        }
        std::filesystem::path          root;
        std::shared_ptr<LauncherTrace> trace = std::make_shared<LauncherTrace>();
        LauncherWindow                 window;
        std::unique_ptr<AuroraModule>  module;
        bool                           failed = false;
    };
} // namespace

TEST_F(LauncherSurfaceTest, DefaultVulkanPreferenceIsEnabledAndRenderPassOptionDisablesIt)
{
    ASSERT_EQ(trace->creations.size(), 1u);
    EXPECT_TRUE(trace->creations.front().vulkan.dynamicRendering);
    module->Shutdown();
    module.reset();
    FileSystemPtr bundle = new NativeFileSystem(FilePath(root.string()));
    module               = std::make_unique<AuroraModule>(std::make_unique<LauncherProvider>(trace), std::move(bundle));
    StartArguments args;
    args.values = {"Aurora.Render", "--aurora-vulkan-render-pass"};
    for (const auto &value : args.values)
        args.args.push_back(value.c_str());
    ASSERT_TRUE(module->Init(args));
    ASSERT_EQ(trace->creations.size(), 2u);
    EXPECT_FALSE(trace->creations.back().vulkan.dynamicRendering);
}

TEST_F(LauncherSurfaceTest, ReplacementWaitsForExactRetirementAndRebindsTheExistingSceneAndView)
{
    uint32_t sources = 0;
    RegisterSource([&](FramePacket &, const LauncherSceneContext &context) {
        EXPECT_EQ(context.scene, (SceneId{0, 1}));
        ++sources;
    });
    std::weak_ptr<const void> old = window.RetainNativeHandle();
    module->Tick(0);
    trace->busy = true;
    window.SetSurface({});
    auto                      intermediate = std::make_shared<int>(2);
    std::weak_ptr<const void> unused       = intermediate;
    window.SetSurface(intermediate);
    intermediate.reset();
    auto latest = std::make_shared<int>(3);
    window.SetSurface(latest);
    EXPECT_TRUE(unused.expired());
    EXPECT_FALSE(old.expired());
    trace->busy = false;
    module->Tick(0);
    EXPECT_EQ(Commands<DestroyViewport>().size(), 1u);
    EXPECT_EQ(Commands<CreateViewport>().size(), 1u);
    const auto before = sources;
    module->Tick(0);
    EXPECT_GT(sources, before);
    trace->events.push_back(ViewportDestroyed{{0, 2}});
    module->Tick(0);
    EXPECT_EQ(Commands<CreateViewport>().size(), 1u);
    trace->events.push_back(ViewportDestroyed{{0, 1}});
    module->Tick(0);
    EXPECT_TRUE(old.expired());
    const auto created = Commands<CreateViewport>();
    ASSERT_EQ(created.size(), 2u);
    EXPECT_EQ(created.back().id, (ViewportId{0, 2}));
    EXPECT_EQ(created.back().desc.nativeWindow, reinterpret_cast<uintptr_t>(latest.get()));
    const auto rebound = Commands<UpdateView>();
    ASSERT_EQ(rebound.size(), 1u);
    EXPECT_EQ(rebound[0].id, (ViewId{0, 1}));
    EXPECT_EQ(rebound[0].desc.output, (ViewportId{0, 2}));
    EXPECT_EQ(Commands<CreateScene>().size(), 1u);
    EXPECT_EQ(Commands<CreateView>().size(), 1u);
    EXPECT_TRUE(Commands<DestroyScene>().empty());
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, SceneSourceServicePublishesTheLauncherAndReleasesCapturesBeforeDrain)
{
    auto *service = Interface<ILauncherSceneSource>::Get();
    ASSERT_EQ(service->GetApi(), static_cast<ILauncherSceneSource *>(module.get()));
    auto               capture  = std::make_shared<int>(7);
    std::weak_ptr<int> retained = capture;
    uint32_t           calls    = 0;
    RegisterSource([capture, &calls](FramePacket &, const LauncherSceneContext &context) {
        EXPECT_EQ(*capture, 7);
        EXPECT_EQ(context.scene, (SceneId{0, 1}));
        ++calls;
    });
    capture.reset();
    module->Tick(0);
    EXPECT_GT(calls, 0u);
    EXPECT_FALSE(retained.expired());
    trace->stopping = [&] {
        EXPECT_EQ(service->GetApi(), nullptr);
        EXPECT_TRUE(retained.expired());
    };
    module->Shutdown();
    EXPECT_EQ(service->GetApi(), nullptr);
    EXPECT_TRUE(retained.expired());
    module->Shutdown();
}

TEST_F(LauncherSurfaceTest, SessionRegistrationRejectsNullCompetitionAndStaleOwners)
{
    auto session = std::make_shared<test::LauncherSceneSession>(nullptr);
    EXPECT_TRUE(std::holds_alternative<RendererError>(module->RegisterSceneSession(nullptr)));
    const auto first = module->RegisterSceneSession(session);
    ASSERT_TRUE(std::holds_alternative<LauncherSceneRegistration>(first));
    EXPECT_TRUE(std::holds_alternative<RendererError>(module->RegisterSceneSession(session)));
    const auto registration = std::get<LauncherSceneRegistration>(first);
    auto       foreign      = registration;
    foreign.host            = Uuid::Create();
    EXPECT_TRUE(module->UnregisterSceneSession(foreign));
    ASSERT_FALSE(module->UnregisterSceneSession(registration));
    const auto second = module->RegisterSceneSession(session);
    ASSERT_TRUE(std::holds_alternative<LauncherSceneRegistration>(second));
    EXPECT_NE(std::get<LauncherSceneRegistration>(second), registration);
    EXPECT_TRUE(module->UnregisterSceneSession(registration));
    EXPECT_FALSE(module->UnregisterSceneSession(std::get<LauncherSceneRegistration>(second)));
}

TEST_F(LauncherSurfaceTest, SessionOwnsCapturesUntilUnregistered)
{
    auto               capture  = std::make_shared<int>(7);
    std::weak_ptr<int> retained = capture;
    const auto         registered =
        module->RegisterSceneSession(std::make_shared<test::LauncherSceneSession>([capture](FramePacket &, const LauncherSceneContext &) {}));
    ASSERT_TRUE(std::holds_alternative<LauncherSceneRegistration>(registered));
    capture.reset();
    EXPECT_FALSE(retained.expired());
    EXPECT_FALSE(module->UnregisterSceneSession(std::get<LauncherSceneRegistration>(registered)));
    EXPECT_TRUE(retained.expired());
}

TEST_F(LauncherSurfaceTest, SelfRemovalKeepsTheCurrentCallAliveAndReplacementWaitsForSceneRetirement)
{
    auto                      capture  = std::make_shared<int>(7);
    std::weak_ptr<int>        retained = capture;
    LauncherSceneRegistration first, second;
    uint32_t                  calls = 0;
    first                           = RegisterSource([&, capture](FramePacket &, const LauncherSceneContext &context) {
        EXPECT_EQ(context.mainView, (ViewId{0, 1}));
        EXPECT_EQ(context.output, (ViewportId{0, 1}));
        EXPECT_EQ(context.extent.width, 64u);
        EXPECT_EQ(context.extent.height, 64u);
        EXPECT_FALSE(module->UnregisterSceneSession(first));
        second = RegisterSource([&](FramePacket &, const LauncherSceneContext &replacement) {
            EXPECT_EQ(replacement.scene, (SceneId{0, 2}));
            ++calls;
        });
        EXPECT_FALSE(retained.expired());
        EXPECT_EQ(*capture, 7);
    });
    capture.reset();
    module->Tick(0);
    EXPECT_TRUE(retained.expired());
    EXPECT_NE(first, second);
    module->Tick(0);
    EXPECT_EQ(Commands<DestroyScene>().size(), 1u);
    EXPECT_EQ(calls, 0u);
    trace->events.push_back(SceneDestroyed{{0, 2}});
    module->Tick(0);
    EXPECT_EQ(calls, 0u);
    trace->events.push_back(SceneDestroyed{{0, 1}});
    module->Tick(0);
    EXPECT_EQ(calls, 1u);
    const auto scenes = Commands<CreateScene>();
    ASSERT_EQ(scenes.size(), 2u);
    EXPECT_EQ(scenes.back().id, (SceneId{0, 2}));
    const auto views = Commands<UpdateView>();
    ASSERT_FALSE(views.empty());
    EXPECT_EQ(views.back().desc.scene, (SceneId{0, 2}));
    EXPECT_FALSE(module->UnregisterSceneSession(second));
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, ShutdownFromAppendDefersDrainUntilTheCurrentCallReturns)
{
    auto               capture  = std::make_shared<int>(7);
    std::weak_ptr<int> retained = capture;
    RegisterSource([&, capture](FramePacket &packet, const LauncherSceneContext &) {
        module->Shutdown();
        EXPECT_EQ(Interface<ILauncherSceneSource>::Get()->GetApi(), nullptr);
        EXPECT_FALSE(retained.expired());
        EXPECT_EQ(*capture, 7);
        packet.readbacks.clear();
    });
    capture.reset();
    trace->stopping = [&] { EXPECT_TRUE(retained.expired()); };
    module->Tick(0);
    EXPECT_TRUE(retained.expired());
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
}

TEST_F(LauncherSurfaceTest, SessionReceivesExactEntityRetirementsAndReusesBridgeSlotsAcrossCycles)
{
    class EmptyResources final : public ISceneResourceSource {
    public:
        SceneResourceResult ResolveMesh(const Uuid &, const Uuid &, RendererInfo) override
        {
            ADD_FAILURE() << "Light-only World must not request mesh resources";
            return {};
        }
    };
    const WorldPtr world = World::CreateWorld();
    auto          *actor = world->CreateActor("Light");
    actor->AddComponent<PointLightComponent>();
    auto bridge = std::make_shared<RenderSceneBridge>(RendererInfo{API::VULKAN, 1}, std::make_shared<EmptyResources>());
    bridge->SetWorld(world.Get());
    RegisterSource(
        [bridge](FramePacket &packet, const LauncherSceneContext &context) {
            EXPECT_FALSE(bridge->Append(packet, context.scene, context.output));
            EXPECT_TRUE(bridge->GetIssues().empty());
        },
        [bridge](const RendererEvent &event) { bridge->OnEvent(event); });
    module->Tick(0);
    for (uint32_t generation = 1; generation <= 8; ++generation) {
        const auto created = Commands<CreateRenderEntity>();
        ASSERT_FALSE(created.empty());
        const auto entity = created.back().id;
        EXPECT_EQ(entity.entity.index, 0u);
        EXPECT_EQ(entity.entity.generation, generation);
        actor->RemoveComponent<PointLightComponent>();
        module->Tick(0);
        const auto destroyed = Commands<DestroyRenderEntity>();
        ASSERT_FALSE(destroyed.empty());
        EXPECT_EQ(destroyed.back().id, entity);
        trace->events.push_back(EntityDestroyed{{entity.scene, {0, generation + 1}}});
        module->Tick(0);
        trace->events.push_back(EntityDestroyed{entity});
        actor->AddComponent<PointLightComponent>();
        module->Tick(0);
    }
    const auto created = Commands<CreateRenderEntity>();
    ASSERT_EQ(created.size(), 9u);
    EXPECT_EQ(created.back().id.entity.index, 0u);
    EXPECT_EQ(created.back().id.entity.generation, 9u);
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, DefaultWorldPresentsWithoutTickingSimulationAndYieldsToExplicitRegistration)
{
    PublishedGameWorld game;
    game.world  = World::CreateWorld();
    auto *light = game.world->CreateActor("Light");
    light->AddComponent<PointLightComponent>();
    game.world->CreateActor("Camera")->AddComponent<CameraComponent>();
    class Clock final : public IWorldSubSystem {
    public:
        void Tick(float delta) override
        {
            elapsed += delta;
        }
        float elapsed = 0;
    };
    auto *clock = new Clock();
    game.world->AddSubSystem(Name("clock"), clock);
    game.world->Tick(0.25f);
    module->Tick(0.25f);
    EXPECT_FLOAT_EQ(clock->elapsed, 0.25f);
    const auto initial = Commands<CreateRenderEntity>();
    ASSERT_EQ(initial.size(), 1u);
    EXPECT_EQ(initial.front().id.scene, (SceneId{0, 1}));
    const auto cameras = Commands<UpdateView>();
    ASSERT_FALSE(cameras.empty());
    EXPECT_EQ(cameras.back().desc.output, (ViewportId{0, 1}));
    EXPECT_GT(cameras.back().revision, 0u);
    uint32_t   explicitCalls = 0;
    const auto explicitOwner = RegisterSource([&](FramePacket &, const LauncherSceneContext &context) {
        EXPECT_EQ(context.scene, (SceneId{0, 2}));
        ++explicitCalls;
    });
    module->Tick(0);
    EXPECT_EQ(explicitCalls, 0u);
    trace->events.push_back(SceneDestroyed{{0, 1}});
    module->Tick(0);
    EXPECT_EQ(explicitCalls, 1u);
    EXPECT_EQ(Commands<CreateRenderEntity>().size(), 1u);
    EXPECT_FALSE(module->UnregisterSceneSession(explicitOwner));
    module->Tick(0);
    trace->events.push_back(SceneDestroyed{{0, 2}});
    module->Tick(0);
    const auto resumed = Commands<CreateRenderEntity>();
    ASSERT_EQ(resumed.size(), 2u);
    EXPECT_EQ(resumed.back().id.scene, (SceneId{0, 3}));
    EXPECT_FLOAT_EQ(clock->elapsed, 0.25f);
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, DefaultWorldWithoutACameraFailsExplicitly)
{
    PublishedGameWorld game;
    game.world = World::CreateWorld();
    game.world->CreateActor("Light")->AddComponent<PointLightComponent>();
    module->Tick(0);
    EXPECT_TRUE(failed);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi()->GetState(), RendererState::STOPPED);
}

TEST_F(LauncherSurfaceTest, ProviderOnlyDoesNotPublishALauncherSceneSource)
{
    module->Shutdown();
    module = std::make_unique<AuroraModule>(std::make_unique<LauncherProvider>(trace), FileSystemPtr{});
    StartArguments args;
    args.values = {"Aurora.Render", "--aurora-provider-only"};
    for (const auto &value : args.values) {
        args.args.push_back(value.c_str());
    }
    ASSERT_TRUE(module->Init(args));
    EXPECT_TRUE(std::holds_alternative<RendererError>(module->RegisterSceneSession(std::make_shared<test::LauncherSceneSession>(nullptr))));
    EXPECT_NE(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<ILauncherSceneSource>::Get()->GetApi(), nullptr);
    module->Shutdown();
    EXPECT_EQ(Interface<ILauncherSceneSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
}

TEST_F(LauncherSurfaceTest, FailedLauncherInitCannotRegisterOrPublishASession)
{
    module->Shutdown();
    auto provider  = std::make_unique<HostProvider>();
    provider->fail = true;
    module         = std::make_unique<AuroraModule>(std::move(provider), FileSystemPtr{});
    EXPECT_FALSE(module->Init({}));
    EXPECT_TRUE(failed);
    const auto result = module->RegisterSceneSession(std::make_shared<test::LauncherSceneSession>(nullptr));
    EXPECT_TRUE(std::holds_alternative<RendererError>(result));
    EXPECT_EQ(Interface<ILauncherSceneSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
}

TEST_F(LauncherSurfaceTest, CompetingSceneSourceIsNeitherReplacedNorUnregistered)
{
    class OtherSource final : public ILauncherSceneSource {
    public:
        std::variant<RendererError, LauncherSceneRegistration> RegisterSceneSession(std::shared_ptr<ILauncherSceneSession>) override
        {
            return RendererError{RendererErrorCode::NOT_READY};
        }
        std::optional<RendererError> UnregisterSceneSession(LauncherSceneRegistration) override
        {
            return RendererError{RendererErrorCode::STALE_HANDLE};
        }
    } other;
    auto *service = Interface<ILauncherSceneSource>::Get();
    service->Register(other);
    module->Shutdown();
    EXPECT_EQ(service->GetApi(), &other);
    module = std::make_unique<AuroraModule>(std::make_unique<LauncherProvider>(trace), FileSystemPtr{});
    EXPECT_FALSE(module->Init({}));
    EXPECT_EQ(service->GetApi(), &other);
    EXPECT_EQ(Interface<IRendererProvider>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
    module->Shutdown();
    EXPECT_EQ(service->GetApi(), &other);
    service->UnRegister();
}

TEST_F(LauncherSurfaceTest, PendingNativeBorrowStaysAliveThroughShutdownDrain)
{
    std::weak_ptr<const void> old = window.RetainNativeHandle();
    trace->busy                   = true;
    window.SetSurface({});
    EXPECT_FALSE(old.expired());
    trace->stopping = [&] { EXPECT_FALSE(old.expired()); };
    module->Shutdown();
    EXPECT_TRUE(old.expired());
}

namespace {
    class ProjectSceneSource final : public IRuntimeSceneSource {
    public:
        ProjectSceneSource()
        {
            Interface<IRuntimeSceneSource>::Get()->Register(*this);
        }
        ~ProjectSceneSource() override
        {
            Interface<IRuntimeSceneSource>::Get()->UnRegister();
        }
        std::optional<RendererError> Append(FramePacket &packet, const RuntimeSceneContext &value) override
        {
            ++appends;
            context = value;
            sequences.push_back(packet.sequence);
            if (fail)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Rejected project scene"};
            ViewDesc camera;
            camera.scene          = value.scene;
            camera.output         = value.output;
            camera.cameraPosition = {3, 4, 5};
            packet.commands.push_back(UpdateView{value.view, camera, 1});
            return {};
        }
        void OnRendererEvent(const RendererEvent &) override
        {
            ++events;
        }
        RuntimeSceneContext   context;
        std::vector<uint64_t> sequences;
        uint32_t              appends = 0, events = 0;
        bool                  fail = false;
    };
} // namespace

TEST_F(LauncherSurfaceTest, ProjectSourceUsesHostContextAndDoesNotAppendAgainWhileBusy)
{
    ProjectSceneSource source;
    module->Tick(.016f);
    ASSERT_EQ(source.appends, 1u);
    EXPECT_EQ(source.context.scene, (SceneId{0, 1}));
    EXPECT_EQ(source.context.view, (ViewId{0, 1}));
    EXPECT_EQ(source.context.output, (ViewportId{0, 1}));
    trace->busy = true;
    module->Tick(.016f);
    const auto calls = source.appends;
    module->Tick(.016f);
    module->Tick(.016f);
    EXPECT_EQ(source.appends, calls);
    trace->busy = false;
    trace->events.push_back(FrameCompleted{1, 1});
    module->Tick(.016f);
    EXPECT_GT(source.events, 0u);
    EXPECT_EQ(source.appends, calls + 1);
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, ProjectSourceTakesPriorityOverDefaultWorld)
{
    PublishedGameWorld game;
    game.world = World::CreateWorld();
    ProjectSceneSource source;
    module->Tick(0);
    EXPECT_EQ(source.appends, 1u);
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, ExplicitSessionTakesPriorityOverProjectSource)
{
    ProjectSceneSource source;
    uint32_t           calls = 0;
    RegisterSource([&](FramePacket &, const LauncherSceneContext &) { ++calls; });
    module->Tick(0);
    EXPECT_EQ(calls, 1u);
    EXPECT_EQ(source.appends, 0u);
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, ProjectSourceErrorStopsHostWithoutSubmittingPartialCommands)
{
    ProjectSceneSource source;
    source.fail = true;
    module->Tick(.016f);
    EXPECT_TRUE(failed);
    EXPECT_EQ(source.appends, 1u);
    EXPECT_TRUE(Commands<UpdateView>().empty());
}

TEST_F(LauncherSurfaceTest, UnregisteredProjectIsNotCalledByLaterHostTicks)
{
    {
        ProjectSceneSource source;
        module->Tick(.016f);
        EXPECT_EQ(source.appends, 1u);
    }
    const auto updates = Commands<UpdateView>().size();
    module->Tick(.016f);
    EXPECT_EQ(Commands<UpdateView>().size(), updates);
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, CameraUpdatesDuringSurfaceLossAreCoalescedAndRebound)
{
    float camera = 1;
    RegisterSource([&](FramePacket &packet, const LauncherSceneContext &context) {
        ViewDesc description;
        description.scene          = context.scene;
        description.output         = context.output;
        description.cameraPosition = {camera, 2, 3};
        packet.commands.push_back(UpdateView{context.mainView, description, 0});
        packet.extensions.push_back({.feature = Name("fixture"), .outputs = {context.output}});
    });
    module->Tick(0);
    window.SetSurface({});
    const auto updates = Commands<UpdateView>().size();
    camera             = 8;
    module->Tick(0);
    EXPECT_EQ(Commands<UpdateView>().size(), updates);
    trace->events.push_back(ViewportDestroyed{{0, 1}});
    module->Tick(0);
    window.SetSurface(std::make_shared<int>(2));
    const auto rebound = Commands<UpdateView>();
    ASSERT_GT(rebound.size(), updates);
    EXPECT_EQ(rebound.back().desc.output, (ViewportId{0, 2}));
    EXPECT_EQ(rebound.back().desc.cameraPosition.x, 8);
    EXPECT_GT(rebound.back().revision, rebound.front().revision);
    module->Tick(0);
    ASSERT_EQ(trace->packets.back()->extensions.size(), 1u);
    EXPECT_EQ(trace->packets.back()->extensions.front().outputs, (std::vector<ViewportId>{{0, 2}}));
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, CloseDuringBackpressureCannotBeRevivedByALaterSurface)
{
    trace->busy = true;
    module->OnWindowClose(&window);
    window.SetSurface(std::make_shared<int>(9));
    trace->busy = false;
    module->Tick(0);
    EXPECT_EQ(Commands<CreateViewport>().size(), 1u);
    EXPECT_EQ(Commands<DestroyViewport>().size(), 1u);
    EXPECT_EQ(Commands<DestroyView>().size(), 1u);
    EXPECT_EQ(Commands<DestroyScene>().size(), 1u);
    trace->events.push_back(ViewportDestroyed{{0, 1}});
    module->Tick(0);
    window.SetSurface(std::make_shared<int>(10));
    module->Tick(0);
    EXPECT_EQ(Commands<CreateViewport>().size(), 1u);
    EXPECT_FALSE(failed);
}

TEST_F(LauncherSurfaceTest, RetryableOutputFailureKeepsTheLauncherRunningUntilRendererFailure)
{
    module->Tick(0);
    trace->events.push_back(ViewportFailed{{0, 1}, {RendererErrorCode::NOT_READY, "retry output query"}, false});
    module->Tick(0);
    EXPECT_FALSE(failed);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi()->GetState(), RendererState::RUNNING);
    EXPECT_TRUE(Commands<DestroyViewport>().empty());
    trace->events.push_back(RendererFailure{1, {RendererErrorCode::UNSUPPORTED, "checked presentation unavailable"}});
    module->Tick(0);
    EXPECT_TRUE(failed);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi()->GetState(), RendererState::STOPPED);
}

TEST_F(LauncherSurfaceTest, SurfaceFailureRequestsReplacementWithoutStoppingTheLauncher)
{
    module->Tick(0);
    trace->events.push_back(ViewportFailed{{0, 1}, {RendererErrorCode::NOT_READY, "surface lost"}, true});
    module->Tick(0);
    EXPECT_EQ(Commands<DestroyViewport>().size(), 1u);
    EXPECT_FALSE(failed);
    trace->events.push_back(ViewportDestroyed{{0, 1}});
    module->Tick(0);
    trace->events.push_back(ViewportFailed{{0, 2}, {RendererErrorCode::UNSUPPORTED, "checked presentation unavailable"}, false});
    module->Tick(0);
    EXPECT_FALSE(failed);
    EXPECT_EQ(Interface<IRenderer>::Get()->GetApi()->GetState(), RendererState::RUNNING);
}

TEST_F(LauncherSurfaceTest, CloseFromSceneSourceDoesNotSubmitThePacketReentrantly)
{
    RegisterSource([&](FramePacket &, const LauncherSceneContext &) { module->OnWindowClose(&window); });
    module->Tick(0);
    EXPECT_EQ(Commands<CreateViewport>().size(), 1u);
    EXPECT_EQ(Commands<DestroyViewport>().size(), 1u);
    EXPECT_EQ(Commands<DestroyScene>().size(), 1u);
    EXPECT_FALSE(failed);
}

namespace {
    class UiBuildCapture final : public FrameGraphBuildContext {
    public:
        explicit UiBuildCapture(API backend)
        {
            inputs.lease.context.backend = backend;
            target.output.viewport       = {0, 1};
            target.output.extent         = {256, 128};
            target.color                 = {1, 0};
            if (backend == API::METAL || backend == API::DX12)
                target.logicalToClip.v[5] = -1;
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
            return GraphImageHandle{1, 1};
        }
        std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &code) override
        {
            // This CPU capture varies coordinate conventions without creating a native shader.
            EXPECT_EQ(code.backend, API::METAL);
            return ShaderPtr(new Shader);
        }
        std::variant<FrameError, SamplerPtr> CreateSampler(const Sampler::Descriptor &) override
        {
            return SamplerPtr(new Sampler);
        }
        std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte> bytes, BufferUsageFlags usage, uint64_t = 0) override
        {
            if (usage.TestBit(BufferUsageFlagBit::VERTEX)) {
                vertices.resize(bytes.size() / sizeof(RenderUiVertex));
                std::memcpy(vertices.data(), bytes.data(), bytes.size());
            }
            return RasterBufferRange{{1, nextBuffer++}, 0, bytes.size()};
        }
        std::variant<FrameError, RasterUniformBinding> WriteUniform(uint32_t, uint32_t, std::span<const std::byte>, ShaderResourceType) override
        {
            ADD_FAILURE() << "UI pass has no uniform buffers";
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        std::variant<FrameError, std::vector<ResolvedRasterDraw>> ResolveDraws(Name, Rect2D, PreparedDrawList, const ShaderVariant *) override
        {
            ADD_FAILURE() << "UI pass has no scene extraction";
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameOperationResult Copy(BufferCopyPass) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameOperationResult Copy(BufferImageCopyPass) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameOperationResult Custom(FrameCustomPass) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameOperationResult ClearImage(ClearImagePass) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameOperationResult Export(GraphBufferExport) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameOperationResult Export(GraphImageHandle image) override
        {
            if (image != target.color)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            target.exportRequested = true;
            return FrameOperationComplete{};
        }
        std::variant<FrameError, GraphImageHandle> CreateImage(const Image::Descriptor &) override
        {
            ADD_FAILURE() << "UI pass uses imported images";
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameOperationResult Raster(FrameRasterPass pass) override
        {
            rasters.push_back(std::move(pass));
            return FrameOperationComplete{};
        }
        FrameOperationResult Compute(FrameComputePass) override
        {
            ADD_FAILURE() << "UI pass has no compute work";
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameBuildInputs             inputs;
        FrameRenderTarget            target;
        std::vector<RenderUiVertex>  vertices;
        std::vector<FrameRasterPass> rasters;
        uint32_t                     nextBuffer = 0;
    };
} // namespace

TEST(UiRenderFeature, MetalDx12AndVulkanKeepTopAndBottomClipsInTheSamePhysicalRows)
{
    RenderUiSnapshot snapshot;
    snapshot.output   = {0, 1};
    snapshot.vertices = {{0, 0}, {1, 0}, {0, 1}};
    snapshot.indices  = {0, 1, 2};
    const RenderResourceKey white{Uuid::Create(), 1, 0, 1};
    for (const auto clip : {std::array{.125f, .125f, .75f, .375f}, std::array{.125f, .625f, .75f, .875f}})
        snapshot.draws.push_back({.firstIndex = 0, .indexCount = 3, .clip = clip, .image = white});
    const auto encoded = EncodeRenderUiSnapshot(Name("ui.clip"), snapshot);
    ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
    constexpr std::string_view     source = R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        struct UiInput { float2 position [[attribute(0)]]; float2 uv [[attribute(1)]]; float4 color [[attribute(2)]]; };
        struct UiVarying { float4 position [[position]]; float2 uv; float4 color; };
        vertex UiVarying VSMain(UiInput input [[stage_in]]) {
            return {float4(input.position, 0, 1), input.uv, input.color};
        }
        fragment float4 FSMain(UiVarying input [[stage_in]], texture2d<float> image [[texture(0)]], sampler imageSampler [[sampler(1)]]) {
            return image.sample(imageSampler, input.uv) * input.color;
        }
    )MSL";
    const std::span<const uint8_t> bytes{reinterpret_cast<const uint8_t *>(source.data()), source.size()};
    ShaderResource                 image{"image", ShaderResourceType::SAMPLED_IMAGE, 3, 0, 1};
    image.texture          = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 4, false, false};
    image.stages           = ShaderStageFlagBit::FS;
    image.declarationOwner = "adaptor-test/Ui.metal";
    ShaderResource sampler{"imageSampler", ShaderResourceType::SAMPLER, 3, 1, 1};
    sampler.sampler          = ShaderSamplerType::REGULAR;
    sampler.stages           = ShaderStageFlagBit::FS;
    sampler.declarationOwner = image.declarationOwner;
    ShaderReflection vertexReflection, fragmentReflection;
    vertexReflection.declarations = fragmentReflection.declarations = {image, sampler};
    fragmentReflection.resources                                    = {image, sampler};
    fragmentReflection.nativeBindings                               = {{3, 0, ShaderStageFlagBit::FS, 0}, {3, 1, ShaderStageFlagBit::FS, 1}};
    fragmentReflection.nativeBindings[0].category                   = ShaderNativeCategory::METAL_TEXTURE;
    fragmentReflection.nativeBindings[1].category                   = ShaderNativeCategory::METAL_SAMPLER;
    RenderTechniqueData program;
    program.backend = API::METAL;
    program.vertex =
        test::MakeTestShaderArtifact(ShaderTarget::MSL, ShaderStageFlagBit::VS, bytes, "VSMain", std::move(vertexReflection), image.declarationOwner);
    program.fragment = test::MakeTestShaderArtifact(ShaderTarget::MSL, ShaderStageFlagBit::FS, bytes, "FSMain", std::move(fragmentReflection),
                                                    image.declarationOwner);
    ASSERT_TRUE(program.vertex);
    ASSERT_TRUE(program.fragment);
    std::string error;
    ASSERT_TRUE(MergeShaderReflections(program.vertex->reflection, program.reflection, error)) << error;
    ASSERT_TRUE(MergeShaderReflections(program.fragment->reflection, program.reflection, error)) << error;
    for (const auto backend : {API::METAL, API::DX12, API::VULKAN}) {
        SCOPED_TRACE(static_cast<uint32_t>(backend));
        auto created = CreateUiRenderFeature(Name("ui.clip"), program);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<IFrameGraphFeature>>(created));
        auto           feature = std::get<std::shared_ptr<IFrameGraphFeature>>(created);
        UiBuildCapture context(backend);
        const auto     result = feature->BuildFrame(context, std::get<FrameExtensionPayload>(encoded));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(result));
        EXPECT_TRUE(context.target.exportRequested);
        ASSERT_EQ(context.rasters.size(), 1u);
        ASSERT_EQ(context.rasters.front().draws.size(), 2u);
        for (size_t draw = 0; draw < 2; ++draw) {
            const auto &scissor = context.rasters.front().draws[draw].scissor;
            EXPECT_EQ(scissor.offset.x, 32);
            EXPECT_EQ(scissor.offset.y, draw == 0 ? 16 : 80);
            EXPECT_EQ(scissor.extent.width, 160u);
            EXPECT_EQ(scissor.extent.height, 32u);
        }
        ASSERT_EQ(context.vertices.size(), 3u);
        EXPECT_EQ(context.vertices.front().y, backend == API::VULKAN ? -1.f : 1.f);
        UiBuildCapture   emptyContext(backend);
        RenderUiSnapshot emptySnapshot;
        emptySnapshot.output    = emptyContext.target.output.viewport;
        const auto emptyPayload = EncodeRenderUiSnapshot(Name("ui.clip"), emptySnapshot);
        ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(emptyPayload));
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->BuildFrame(emptyContext, std::get<FrameExtensionPayload>(emptyPayload))));
        ASSERT_EQ(emptyContext.rasters.size(), 1u);
        EXPECT_TRUE(emptyContext.rasters.front().draws.empty());
        EXPECT_EQ(emptyContext.rasters.front().load, LoadOp::CLEAR);
        EXPECT_TRUE(emptyContext.target.exportRequested);
        feature->OnRetired();
    }
}

TEST(UiRenderFeature, RejectsNonFiniteUvsAndCoalescesAdjacentCompatibleDraws)
{
    constexpr std::string_view     source = R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        struct UiInput { float2 position [[attribute(0)]]; float2 uv [[attribute(1)]]; float4 color [[attribute(2)]]; };
        struct UiVarying { float4 position [[position]]; float2 uv; float4 color; };
        vertex UiVarying VSMain(UiInput input [[stage_in]]) { return {float4(input.position, 0, 1), input.uv, input.color}; }
        fragment float4 FSMain(UiVarying input [[stage_in]], texture2d<float> image [[texture(0)]], sampler imageSampler [[sampler(1)]]) {
            return image.sample(imageSampler, input.uv) * input.color;
        }
    )MSL";
    std::vector<uint8_t> bytes(source.size());
    std::memcpy(bytes.data(), source.data(), source.size());
    ShaderResource image{"image", ShaderResourceType::SAMPLED_IMAGE, 3, 0, 1};
    image.texture          = {ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 4, false, false};
    image.stages           = ShaderStageFlagBit::FS;
    image.declarationOwner = "adaptor-test/UiCoalesce.metal";
    ShaderResource sampler{"imageSampler", ShaderResourceType::SAMPLER, 3, 1, 1};
    sampler.sampler          = ShaderSamplerType::REGULAR;
    sampler.stages           = ShaderStageFlagBit::FS;
    sampler.declarationOwner = image.declarationOwner;
    ShaderReflection vsRefl, fsRefl;
    vsRefl.declarations = fsRefl.declarations = {image, sampler};
    fsRefl.resources                          = {image, sampler};
    fsRefl.nativeBindings                     = {{3, 0, ShaderStageFlagBit::FS, 0}, {3, 1, ShaderStageFlagBit::FS, 1}};
    fsRefl.nativeBindings[0].category         = ShaderNativeCategory::METAL_TEXTURE;
    fsRefl.nativeBindings[1].category         = ShaderNativeCategory::METAL_SAMPLER;
    RenderTechniqueData program;
    program.backend = API::METAL;
    program.vertex   = test::MakeTestShaderArtifact(ShaderTarget::MSL, ShaderStageFlagBit::VS, bytes, "VSMain", std::move(vsRefl), image.declarationOwner);
    program.fragment = test::MakeTestShaderArtifact(ShaderTarget::MSL, ShaderStageFlagBit::FS, bytes, "FSMain", std::move(fsRefl), image.declarationOwner);
    ASSERT_TRUE(program.vertex);
    ASSERT_TRUE(program.fragment);
    std::string error;
    ASSERT_TRUE(MergeShaderReflections(program.vertex->reflection, program.reflection, error)) << error;
    ASSERT_TRUE(MergeShaderReflections(program.fragment->reflection, program.reflection, error)) << error;

    auto created = CreateUiRenderFeature(Name("ui.coalesce"), program);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<IFrameGraphFeature>>(created));
    auto feature = std::get<std::shared_ptr<IFrameGraphFeature>>(created);

    const RenderResourceKey texA{Uuid::CreateWithSeed(9101), 1, 0, 1};
    const RenderResourceKey texB{Uuid::CreateWithSeed(9102), 1, 0, 1};

    // Non-finite UVs (NaN, +Inf, -Inf) must be rejected by both EncodeRenderUiSnapshot and Validate.
    for (const float badUv : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        RenderUiSnapshot bad;
        bad.output   = {0, 1};
        bad.vertices = {{0, 0, badUv, 0}, {1, 0}, {0, 1}};
        bad.indices  = {0, 1, 2};
        bad.draws    = {{.firstIndex = 0, .indexCount = 3, .clip = {0.f, 0.f, 1.f, 1.f}, .image = texA}};
        EXPECT_TRUE(std::holds_alternative<RendererError>(EncodeRenderUiSnapshot(Name("ui.coalesce"), bad)));
    }

    // 3 adjacent compatible draws coalesce into 1 RasterDraw; a 4th with a different clip stays separate.
    RenderUiSnapshot snapshot;
    snapshot.output   = {0, 1};
    snapshot.vertices = {{0, 0}, {1, 0}, {0, 1}};
    snapshot.indices  = {0, 1, 2, 0, 1, 2, 0, 1, 2, 0, 1, 2};
    const std::array<float, 4> clipA{0.f, 0.f, 1.f, 1.f};
    const std::array<float, 4> clipB{0.f, 0.f, 0.5f, 0.5f};
    snapshot.draws = {
        {.firstIndex = 0, .indexCount = 3, .clip = clipA, .image = texA},
        {.firstIndex = 3, .indexCount = 3, .clip = clipA, .image = texA},
        {.firstIndex = 6, .indexCount = 3, .clip = clipA, .image = texA},
        {.firstIndex = 9, .indexCount = 3, .clip = clipB, .image = texB},
    };
    const auto encoded = EncodeRenderUiSnapshot(Name("ui.coalesce"), snapshot);
    ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
    const auto &payload = std::get<FrameExtensionPayload>(encoded);
    EXPECT_FALSE(feature->Validate(payload));

    // Mutate serialized vertex u in payload directly to NaN and verify Validate rejects it.
    auto        tampered = payload;
    const float nanVal   = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(tampered.bytes.data() + 16 + offsetof(RenderUiVertex, u), &nanVal, sizeof(float));
    EXPECT_TRUE(feature->Validate(tampered).has_value());

    UiBuildCapture ctx(API::VULKAN);
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->BuildFrame(ctx, payload)));
    ASSERT_EQ(ctx.rasters.size(), 1u);
    ASSERT_EQ(ctx.rasters.front().draws.size(), 2u);
    ASSERT_TRUE(ctx.rasters.front().draws[0].indexed.has_value());
    ASSERT_TRUE(ctx.rasters.front().draws[1].indexed.has_value());
    EXPECT_EQ(ctx.rasters.front().draws[0].indexed->command.indexCount, 9u);
    EXPECT_EQ(ctx.rasters.front().draws[0].indexed->command.firstIndex, 0u);
    EXPECT_EQ(ctx.rasters.front().draws[1].indexed->command.indexCount, 3u);
    EXPECT_EQ(ctx.rasters.front().draws[1].indexed->command.firstIndex, 9u);
    feature->OnRetired();
}

TEST(RendererWorkerDefaults, BoundedHeuristicScalesWithCoreCount)
{
    const auto autoDetected = ResolveDefaultRendererWorkers(0);
    EXPECT_GE(autoDetected.first, 1u);
    EXPECT_LE(autoDetected.first, 4u);
    EXPECT_EQ(autoDetected.first, autoDetected.second);

    const auto single = ResolveDefaultRendererWorkers(1);
    EXPECT_EQ(single.first, 1u);
    EXPECT_EQ(single.second, 1u);

    const auto dual = ResolveDefaultRendererWorkers(2);
    EXPECT_EQ(dual.first, 1u);
    EXPECT_EQ(dual.second, 1u);

    const auto quad = ResolveDefaultRendererWorkers(4);
    EXPECT_EQ(quad.first, 2u);
    EXPECT_EQ(quad.second, 2u);

    const auto eight = ResolveDefaultRendererWorkers(8);
    EXPECT_EQ(eight.first, 2u);
    EXPECT_EQ(eight.second, 2u);

    const auto twelve = ResolveDefaultRendererWorkers(12);
    EXPECT_EQ(twelve.first, 3u);
    EXPECT_EQ(twelve.second, 3u);

    const auto sixteen = ResolveDefaultRendererWorkers(16);
    EXPECT_EQ(sixteen.first, 4u);
    EXPECT_EQ(sixteen.second, 4u);

    const auto many = ResolveDefaultRendererWorkers(64);
    EXPECT_EQ(many.first, 4u);
    EXPECT_EQ(many.second, 4u);
}

TEST_F(AuroraModuleLifecycleTest, DefaultWorkersAndCliOverridesForWorkersAndAliasingMode)
{
    {
        auto         provider = std::make_unique<HostProvider>();
        const auto  *source   = provider.get();
        AuroraModule module(std::move(provider), {});
        ASSERT_TRUE(module.Init({}));
        const auto defaults = ResolveDefaultRendererWorkers();
        EXPECT_EQ(source->configuration.prepareWorkers, defaults.first);
        EXPECT_EQ(source->configuration.encodeWorkers, defaults.second);
        EXPECT_EQ(source->configuration.transientAliasingMode, TransientAliasingMode::HEAP);
        module.Shutdown();
    }
    {
        auto           provider = std::make_unique<HostProvider>();
        const auto    *source   = provider.get();
        AuroraModule   module(std::move(provider), {});
        StartArguments args;
        args.args = {"AuroraModuleLifecycleTest", "--aurora-prepare-workers", "3", "--aurora-encode-workers", "4",
                     "--aurora-transient-aliasing", "heap"};
        ASSERT_TRUE(module.Init(args));
        EXPECT_EQ(source->configuration.prepareWorkers, 3u);
        EXPECT_EQ(source->configuration.encodeWorkers, 4u);
        EXPECT_EQ(source->configuration.transientAliasingMode, TransientAliasingMode::HEAP);
        module.Shutdown();
    }
    {
        auto           provider = std::make_unique<HostProvider>();
        const auto    *source   = provider.get();
        AuroraModule   module(std::move(provider), {});
        StartArguments args;
        args.args = {"AuroraModuleLifecycleTest", "--aurora-transient-aliasing", "object"};
        ASSERT_TRUE(module.Init(args));
        EXPECT_EQ(source->configuration.transientAliasingMode, TransientAliasingMode::OBJECT);
        module.Shutdown();
    }
    for (const auto &badArgs : {std::vector<const char *>{"t", "--aurora-prepare-workers", "0"},
                                std::vector<const char *>{"t", "--aurora-encode-workers", "65"},
                                std::vector<const char *>{"t", "--aurora-transient-aliasing", "invalid"}}) {
        auto           provider = std::make_unique<HostProvider>();
        AuroraModule   module(std::move(provider), {});
        StartArguments args;
        args.args = badArgs;
        EXPECT_FALSE(module.Init(args));
        module.Shutdown();
    }
}

TEST(SceneExtensionRetirementQueueTest, FiltersBySessionEpochDeduplicatesAndIsolatesScenes)
{
    aurora::test::SceneExtensionRetirementScope scope;
    auto *queue = SceneExtensionRetirementQueue::Get();
    std::vector<SceneExtensionRetirement> scratch;
    queue->Drain(scratch);

    const RenderFeatureId sceneA{BuiltinRenderFeatureIndex::RUNTIME_SCENE, 1};
    const RenderFeatureId sceneB{BuiltinRenderFeatureIndex::EDITOR_SCENE, 1};
    const RenderFeatureId extParticle{BuiltinRenderFeatureIndex::PARTICLE, 1};
    const RenderFeatureId extWeather{BuiltinRenderFeatureIndex::WEATHER, 2};

    queue->Request(extParticle, sceneA, 1, 10);
    queue->Request(extParticle, sceneA, 2, 10);
    queue->Request(extParticle, sceneA, 2, 10); // duplicate must be ignored
    queue->Request(extWeather, sceneB, 2, 20);

    std::vector<SceneExtensionRetirement> drained;
    queue->DrainForSession(sceneA, 2, 10, drained);
    ASSERT_EQ(drained.size(), 1u);
    EXPECT_EQ(drained.front().extension, extParticle);
    EXPECT_EQ(drained.front().hostEpoch, 2u);
    EXPECT_EQ(drained.front().deviceEpoch, 10u);

    // Other scene's retirement must stay intact; stale epoch 1 for sceneA must have been pruned.
    std::vector<SceneExtensionRetirement> remaining;
    queue->DrainForSession(sceneB, 2, 20, remaining);
    ASSERT_EQ(remaining.size(), 1u);
    EXPECT_EQ(remaining.front().extension, extWeather);

    queue->Request(extParticle, sceneA, 3, 11);
    queue->ClearForSession(sceneA, 3, 11);
    scratch.clear();
    queue->Drain(scratch);
    EXPECT_TRUE(scratch.empty());
}

TEST_F(LauncherSurfaceTest, GameWorldReleaseImmediatelyDropsDefaultWorldSessionReference)
{
    PublishedGameWorld game;
    game.world  = World::CreateWorld();
    auto *light = game.world->CreateActor("Light");
    light->AddComponent<PointLightComponent>();
    game.world->CreateActor("Camera")->AddComponent<CameraComponent>();

    bool detached = false;
    class DetachProbe final : public IWorldSubSystem {
    public:
        explicit DetachProbe(bool &flag) : detached(flag) {}
        void OnDetachFromWorld(World &) override { detached = true; }
        bool &detached;
    };
    game.world->AddSubSystem(Name("detach_probe"), new DetachProbe(detached));

    module->Tick(0.016f);
    EXPECT_FALSE(detached);

    // Simulating GameApplication::ReleaseWorld() must release the World before AuroraModule::Shutdown().
    WorldPtr local = game.world;
    game.world     = nullptr;
    GameWorldEvent::BroadCast(&IGameWorldEvent::OnGameWorldChanged, nullptr);
    local = nullptr;
    EXPECT_TRUE(detached);
    EXPECT_FALSE(failed);
}
