//
// Aurora launcher producer; native command ownership stays with IRenderer.
//

#include <aurora/adaptor/AuroraModule.h>
#include <aurora/adaptor/renderer/AssetExecutorStreamingScheduler.h>
#include <aurora/adaptor/renderer/ISceneLightInputProvider.h>
#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>
#include <aurora/adaptor/renderer/SceneRenderExtensionSourceRegistry.h>

#include <array>
#include <aurora/adaptor/renderer/IRuntimeSceneSource.h>
#include <aurora/adaptor/renderer/RenderSceneBridge.h>
#include <aurora/adaptor/renderer/SceneAssetSource.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/renderer/streaming/TextureStreamingCvars.h>
#include <aurora/shader/ShaderCacheService.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderUsage.h>
#include <charconv>
#include <core/cmdline/CmdParser.h>
#include <core/logger/Logger.h>
#include <core/name/Name.h>
#include <framework/asset/AssetManager.h>
#include <framework/budget/BudgetCoordinator.h>
#include <framework/interface/IModule.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/platform/PlatformBase.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/window/NativeWindowManager.h>
#include <framework/world/IGameWorld.h>
#include <framework/world/World.h>
#include <string_view>
#include <utility>

static const char *TAG = "AuroraModule";

namespace sky::aurora {

    namespace {
        // Runtime host scene feature id; extensions register against this scene.
        constexpr RenderFeatureId RUNTIME_SCENE_FEATURE_ID{BuiltinRenderFeatureIndex::RUNTIME_SCENE, 1};
    } // namespace

    struct AuroraModule::SceneSession {
        LauncherSceneRegistration              registration;
        std::shared_ptr<ILauncherSceneSession> session;
        World                                 *defaultWorld = nullptr;
        std::shared_ptr<ISceneResourceSource>  resources;
    };

    AuroraModule::AuroraModule() = default;

    AuroraModule::AuroraModule(std::unique_ptr<IRendererProvider> source, FileSystemPtr root) : bundle(std::move(root)), provider(std::move(source))
    {
    }

    AuroraModule::~AuroraModule()
    {
        Shutdown();
    }

    std::variant<RendererError, LauncherSceneRegistration> AuroraModule::RegisterSceneSession(std::shared_ptr<ILauncherSceneSession> session)
    {
        if (std::this_thread::get_id() != sceneThread)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene registration requires the launcher thread"};
        if (!host.Get() || providerOnly || closed || Interface<ILauncherSceneSource>::Get()->GetApi() != this)
            return RendererError{RendererErrorCode::NOT_READY, "Launcher scene service is unavailable"};
        if (!session)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene registration requires a session"};
        if (sceneSession && !sceneSession->defaultWorld)
            return RendererError{RendererErrorCode::NOT_READY, "A launcher scene session is already registered"};
        if (sessionGeneration == UINT64_MAX)
            return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Scene registration generation exhausted"};
        const LauncherSceneRegistration registration{sceneOwner, ++sessionGeneration};
        if (sceneSession)
            resetScene = started;
        sceneSession = std::make_shared<SceneSession>(SceneSession{registration, std::move(session)});
        return registration;
    }

    std::optional<RendererError> AuroraModule::UnregisterSceneSession(LauncherSceneRegistration registration)
    {
        if (std::this_thread::get_id() != sceneThread)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene removal requires the launcher thread"};
        if (!sceneSession || sceneSession->registration != registration)
            return RendererError{RendererErrorCode::STALE_HANDLE, "Scene registration does not own the active session"};
        sceneSession.reset();
        resetScene = started;
        return {};
    }

    namespace {
        class DefaultWorldSession final : public ILauncherSceneSession {
        public:
            DefaultWorldSession(World *world, RendererInfo info, std::shared_ptr<ISceneResourceSource> resources)
                : world(world), bridge(info, std::move(resources))
            {
                bridge.SetWorld(this->world.Get());
            }
            std::optional<RendererError> Append(FramePacket &packet, const LauncherSceneContext &context) override
            {
                if (const auto error = bridge.Append(packet, context.scene, context.output))
                    return error;
                if (!bridge.GetIssues().empty())
                    return bridge.GetIssues().front();
                if (!context.extent.width || !context.extent.height)
                    return {};
                const auto camera = bridge.Camera(context.scene, context.output, context.extent);
                if (!camera)
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Default World requires a valid camera"};
                packet.commands.push_back(UpdateView{context.mainView, *camera, 0});
                return {};
            }
            void OnEvent(const RendererEvent &event) override
            {
                bridge.OnEvent(event);
            }

        private:
            WorldPtr          world;
            RenderSceneBridge bridge;
        };

        API ParseApi(const std::string &name)
        {
            if (name == "vulkan" || name == "vk") {
                return API::VULKAN;
            }
            if (name == "dx12" || name == "d3d12") {
                return API::DX12;
            }
            if (name == "metal") {
                return API::METAL;
            }
            return API::DEFAULT;
        }
    } // namespace

    std::optional<RendererError> AuroraModule::ProcessArgs(const StartArguments &args)
    {
        mApi              = API::DEFAULT;
        providerOnly      = false;
        vulkanConfig      = {};
        rendererConfig    = {};
        const auto [defaultPrepare, defaultEncode] = ResolveDefaultRendererWorkers();
        rendererConfig.prepareWorkers              = defaultPrepare;
        rendererConfig.encodeWorkers               = defaultEncode;
        shaderUsagePath   = {};
        shaderCacheConfig = {};
        ParseShaderCacheHostArgs(args, shaderCacheConfig);
        struct IntArgSpec {
            std::string_view              flag;
            uint32_t RendererInitInfo::*  member;
            uint32_t                      maxValue;
            const char                   *rangeText;
        };
        constexpr std::array<IntArgSpec, 5> budgets{{
            {"--aurora-resource-descriptors", &RendererInitInfo::resourceDescriptors, RendererInitInfo::MAX_DESCRIPTOR_COUNT, "[1, 65536]"},
            {"--aurora-sampler-descriptors", &RendererInitInfo::samplerDescriptors, RendererInitInfo::MAX_DESCRIPTOR_COUNT, "[1, 65536]"},
            {"--aurora-descriptor-sets", &RendererInitInfo::descriptorSets, RendererInitInfo::MAX_DESCRIPTOR_COUNT, "[1, 65536]"},
            {"--aurora-prepare-workers", &RendererInitInfo::prepareWorkers, 64u, "[1, 64]"},
            {"--aurora-encode-workers", &RendererInitInfo::encodeWorkers, 64u, "[1, 64]"},
        }};
        std::array<bool, budgets.size()> seen{};
        bool                             seenAliasing = false;
        for (size_t i = 1; i < args.args.size(); ++i) {
            if (!args.args[i])
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Renderer argument is null"};
            const std::string_view argument(args.args[i]);
            const auto             name = argument.substr(0, argument.find('='));
            if (name == "--aurora-transient-aliasing") {
                if (seenAliasing || name != argument || i + 1 == args.args.size() || !args.args[i + 1])
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT,
                                         "--aurora-transient-aliasing requires one separate argument (object|heap) without duplicates"};
                seenAliasing = true;
                const std::string_view mode(args.args[++i]);
                if (mode == "object")
                    rendererConfig.transientAliasingMode = TransientAliasingMode::OBJECT;
                else if (mode == "heap")
                    rendererConfig.transientAliasingMode = TransientAliasingMode::HEAP;
                else
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, "--aurora-transient-aliasing must be 'object' or 'heap'"};
                continue;
            }
            for (size_t index = 0; index < budgets.size(); ++index) {
                if (name != budgets[index].flag)
                    continue;
                if (seen[index] || name != argument || i + 1 == args.args.size() || !args.args[i + 1])
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT,
                                         std::string(name) + " requires one separate decimal integer argument without duplicates"};
                seen[index] = true;
                const std::string_view value(args.args[++i]);
                uint32_t               count  = 0;
                const auto             parsed = std::from_chars(value.data(), value.data() + value.size(), count);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !count || count > budgets[index].maxValue)
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT,
                                         std::string(name) + " must be a decimal integer in " + budgets[index].rangeText};
                rendererConfig.*budgets[index].member = count;
                break;
            }
        }
        CmdOptions options("Aurora Render Module", "Aurora Render Module");
        options.allow_unrecognised_options();
        options.add_options()("r,rhi", "RHI Type", CmdValue<std::string>());
        options.add_options()("aurora-provider-only", "Register the Renderer provider without creating a host");
        options.add_options()("aurora-vulkan-render-pass", "Disable Vulkan dynamic rendering");
        options.add_options()("aurora-shader-usage", "Write collected shader variants to this JSON path", CmdValue<std::string>());

        if (args.args.empty()) {
            return {};
        }

        auto result                   = options.parse(static_cast<int32_t>(args.args.size()), args.args.data());
        providerOnly                  = result.count("aurora-provider-only") != 0u;
        vulkanConfig.dynamicRendering = result.count("aurora-vulkan-render-pass") == 0u;
        if (result.count("rhi") != 0u) {
            mApi = ParseApi(result["rhi"].as<std::string>());
        }
        if (result.count("aurora-shader-usage") != 0u) {
            shaderUsagePath = result["aurora-shader-usage"].as<std::string>();
        }
        return {};
    }

    std::optional<RendererError> AuroraModule::UpdateDefaultSceneSession()
    {
        if (sceneSession && !sceneSession->defaultWorld)
            return {};
        if (Interface<IRuntimeSceneSource>::Get()->GetApi()) {
            if (sceneSession)
                return UnregisterSceneSession(sceneSession->registration);
            return {};
        }
        const auto *service = Interface<IGameWorld>::Get()->GetApi();
        auto       *world   = service ? service->GetWorld() : nullptr;
        if (sceneSession && sceneSession->defaultWorld == world)
            return {};
        if (sceneSession) {
            if (const auto error = UnregisterSceneSession(sceneSession->registration))
                return error;
        }
        if (!world)
            return {};
        auto root = bundle;
        if (!root && Platform::Get()->GetImpl())
            root = Platform::Get()->GetBundleFileSystem();
        if (!root)
            return RendererError{RendererErrorCode::NOT_READY, "Default World shader bundle is unavailable"};
#if SKY_DEVELOP
        constexpr auto mode = ShaderResourceMode::DEVELOPMENT;
#else
        constexpr auto mode = ShaderResourceMode::PRODUCTS;
#endif
        auto resources = LoadShaderResources(*root, host.Get()->GetInfo().backend, mode);
        if (const auto *error = std::get_if<std::string>(&resources))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Default World shader resources are unavailable: " + *error};
        auto &shaders = std::get<ShaderResources>(resources);
        auto  source  = CreateSceneAssetSource(
            std::move(shaders), [](const Uuid &id) { return AssetManager::Get()->LoadAsset(id, AssetLoadPolicy::ProductsOnly); });
        if (!source)
            return RendererError{RendererErrorCode::NOT_READY, "Default World asset source is unavailable"};
        const auto registered = RegisterSceneSession(std::make_shared<DefaultWorldSession>(world, host.Get()->GetInfo(), source));
        if (const auto *error = std::get_if<RendererError>(&registered))
            return *error;
        sceneSession->defaultWorld = world;
        sceneSession->resources    = std::move(source);
        return {};
    }

    bool AuroraModule::Init(const StartArguments &args)
    {
        auto *service = Interface<IRendererProvider>::Get();
        if (service->GetApi() != nullptr) {
            return service->GetApi() == provider.get();
        }
        if (const auto error = ProcessArgs(args)) {
            LOG_E(TAG, "%s", error->message.c_str());
            return false;
        }
        auto *sceneService = Interface<ILauncherSceneSource>::Get();
        if (!providerOnly && sceneService->GetApi() != nullptr) {
            LOG_E(TAG, "Launcher scene source is already registered");
            return false;
        }
        if (!shaderUsagePath.empty()) {
            ShaderUsageStore::Clear();
            ShaderUsageStore::SetEnabled(true);
        }

        if (!streamingCvarsActive) {
            InitTextureStreamingCvars();
            streamingCvarsActive = true;
        }
        if (!provider)
            provider = CreateRendererProvider();
        if (providerOnly) {
            service->Register(*provider);
            return true;
        }
#if SKY_DEVELOP
        if (!ShaderCacheService::Get().GetDefaultLocalCache()) {
            ownsLocalShaderCache = ConfigureHostDevelopmentShaderCache(shaderCacheConfig);
        }
#endif
        RendererInitInfo info    = rendererConfig;
        info.backend             = mApi;
        info.vulkan              = vulkanConfig;
        info.streamingScheduler  = AssetExecutorStreamingScheduler::Get();
        info.onMemoryInfoUpdated = [](const DeviceMemoryInfo &memory) {
            if (auto *coord = BudgetCoordinator::Get(); coord != nullptr && coord->IsInitialized()) {
                coord->UpdateHardwareMemory({
                    .valid           = memory.valid,
                    .budgetBytes     = memory.budgetBytes,
                    .usageBytes      = memory.usageBytes,
                    .availableBytes  = memory.availableBytes,
                    .isUnifiedMemory = memory.isUnifiedMemory,
                });
            }
        };
#if SKY_ENABLE_GPU_VALIDATION
        info.enableValidation = true;
#endif
        if (const auto error = host.Init(*provider, info)) {
            Fail(*error);
            Shutdown();
            return false;
        }
        const auto active = host.Get()->GetInfo();
        LOG_I(TAG, "Renderer host ready: backend=%u epoch=%llu workers=%u/%u aliasing=%s", static_cast<unsigned>(active.backend),
              static_cast<unsigned long long>(active.deviceEpoch), active.prepareWorkers, active.encodeWorkers,
              active.transientAliasingMode == TransientAliasingMode::HEAP ? "heap" : "object");
        service->Register(*provider);
        sceneThread = std::this_thread::get_id();
        sceneService->Register(*this);
        return true;
    }

    void AuroraModule::Start()
    {
        if (!host.Get() || started)
            return;
        void *handle = nullptr;
        if (auto *system = Interface<ISystemNotify>::Get()->GetApi())
            handle = system->GetMainWindowHandle();
        window = NativeWindowManager::Get()->GetMainWindow();
        if (!handle && Platform::Get()->GetImpl())
            handle = Platform::Get()->GetMainWinHandle();
        if (!handle && !window) {
            Fail({RendererErrorCode::NOT_READY, "Launcher requires a main window"});
            return;
        }
        if (window && window->GetNativeHandle() == handle) {
            extent = {window->GetWidth(), window->GetHeight()};
            window->SetCloseDeferred(true);
            Event<IWindowEvent>::Connect(window, this);
        } else {
            window = nullptr;
        }
        desiredSurface      = reinterpret_cast<uintptr_t>(handle);
        desiredSurfaceLease = window ? window->RetainNativeHandle() : nullptr;
        pending             = std::make_unique<FramePacket>();
        pending->sequence   = ++sequence;
        auto root           = bundle;
        if (!root && Platform::Get()->GetImpl())
            root = Platform::Get()->GetBundleFileSystem();
        if (!root) {
            Fail({RendererErrorCode::INVALID_ARGUMENT, "Shader resource bundle is unavailable"});
            return;
        }
#if SKY_DEVELOP
        constexpr auto mode = ShaderResourceMode::DEVELOPMENT;
#else
        constexpr auto mode = ShaderResourceMode::PRODUCTS;
#endif
        auto resources = LoadShaderResources(*root, host.Get()->GetInfo().backend, mode);
        if (const auto *error = std::get_if<std::string>(&resources)) {
            Fail({RendererErrorCode::INVALID_ARGUMENT, "Shader resource registration failed: " + *error});
            return;
        }
        shaderResources = std::move(std::get<ShaderResources>(resources));
        if (const auto error = RegisterScenePass(*pending, RUNTIME_SCENE_FEATURE_ID, shaderResources)) {
            Fail(*error);
            return;
        }
        if (const auto error = scene.Create(*pending, {0, sceneGeneration}, {Name("main")})) {
            Fail(*error);
            return;
        }
        UpdateOutput(*pending);
        ++hostEpoch;
        started = true;
    }

    void AuroraModule::Fail(const RendererError &error)
    {
        LOG_E(TAG, "renderer host failed: %s", error.message.c_str());
        pending.reset();
        if (host.Get())
            host.Get()->RequestShutdown();
        if (auto *system = Interface<ISystemNotify>::Get()->GetApi())
            system->SetExit();
    }

    void AuroraModule::PollEvents()
    {
        std::array<RendererEvent, 32> events;
        size_t                        count = 0;
        do {
            count = host.Get()->PollEvents(events);
            for (const auto &event : std::span(events).first(count)) {
                scene.OnEvent(event);
                const auto active = sceneSession;
                if (active)
                    active->session->OnEvent(event);
                else if (auto *source = Interface<IRuntimeSceneSource>::Get()->GetApi())
                    source->OnRendererEvent(event);
                if (shutdownRequested)
                    return;
                if (const auto *failure = std::get_if<RendererFailure>(&event))
                    Fail(failure->error);
                if (const auto *failure = std::get_if<ViewportFailed>(&event); failure && failure->viewport == viewport) {
                    if (failure->requiresReplacement)
                        replaceOutput = true;
                    else
                        LOG_W(TAG, "viewport %u unavailable: %s", failure->viewport.index, failure->error.message.c_str());
                }
                if (const auto *destroyed = std::get_if<ViewportDestroyed>(&event);
                    destroyed && destroyed->viewport == viewport && outputState == OutputState::RETIRING) {
                    activeSurfaceLease.reset();
                    activeSurface = 0;
                    outputState   = OutputState::ABSENT;
                    if (closed && window)
                        window->SetCloseDeferred(false);
                    if (viewport.generation == UINT32_MAX)
                        Fail({RendererErrorCode::OUT_OF_MEMORY, "Launcher viewport generation exhausted"});
                    else
                        ++viewport.generation;
                }
            }
        } while (count == events.size());
    }

    void AuroraModule::Tick(float delta)
    {
        Pump(delta, true);
    }

    void AuroraModule::UpdateOutput(FramePacket &packet)
    {
        if (outputState == OutputState::LIVE && (closed || replaceOutput || desiredSurface != activeSurface)) {
            packet.commands.push_back(DestroyViewport{viewport});
            outputState   = OutputState::RETIRING;
            replaceOutput = false;
        }
        if (closed || outputState != OutputState::ABSENT || !desiredSurface || !scene.GetSceneId().IsValid())
            return;
        ViewportDesc output;
        output.kind         = ViewportKind::NATIVE_WINDOW;
        output.extent       = extent;
        output.format       = PixelFormat::BGRA8_UNORM;
        output.nativeWindow = desiredSurface;
        activeSurface       = desiredSurface;
        activeSurfaceLease  = desiredSurfaceLease;
        packet.commands.push_back(CreateViewport{viewport, output});
        viewDescription.scene  = scene.GetSceneId();
        viewDescription.output = viewport;
        if (viewCreated)
            packet.commands.push_back(UpdateView{view, viewDescription, 0});
        else {
            packet.commands.push_back(CreateView{view, viewDescription});
            viewCreated = true;
        }
        outputState     = OutputState::LIVE;
        replaceOutput   = false;
        submittedExtent = extent;
        revision        = 0;
    }

    bool AuroraModule::UpdateScene(FramePacket &packet)
    {
        if (resetScene && scene.GetSceneId().IsValid()) {
            if (const auto error = scene.Destroy(packet)) {
                Fail(*error);
                return false;
            }
        }
        if (!resetScene || scene.IsRetiring())
            return !scene.IsRetiring();
        if (sceneGeneration == UINT32_MAX) {
            Fail({RendererErrorCode::OUT_OF_MEMORY, "Launcher scene generation exhausted"});
            return false;
        }
        if (const auto error = scene.Create(packet, {0, ++sceneGeneration}, {Name("main")})) {
            Fail(*error);
            return false;
        }
        resetScene            = false;
        viewDescription.scene = scene.GetSceneId();
        if (viewCreated && outputState == OutputState::LIVE)
            packet.commands.push_back(UpdateView{view, viewDescription, 0});
        return true;
    }

    void AuroraModule::Pump(float delta, bool produceScene)
    {
        if (pumping || !host.Get())
            return;
        pumping = true;
        struct PumpGuard {
            bool         &active;
            bool         &shutdown;
            AuroraModule &owner;
            ~PumpGuard()
            {
                active = false;
                if (shutdown) {
                    shutdown = false;
                    owner.Shutdown();
                }
            }
        } guard{pumping, shutdownRequested, *this};
        PollEvents();
        if (shutdownRequested || !started || host.Get()->GetState() != RendererState::RUNNING)
            return;
        if (pending) {
            const auto result = host.Get()->TrySubmit(pending);
            if (result.status == PacketSubmitStatus::REJECTED)
                Fail(result.error);
            if (result.status != PacketSubmitStatus::ACCEPTED)
                return;
        }
        if (retiring)
            return;
        if (!closed) {
            if (const auto error = UpdateDefaultSceneSession()) {
                Fail(*error);
                return;
            }
        }
        pending               = std::make_unique<FramePacket>();
        pending->sequence     = ++sequence;
        pending->deltaSeconds = delta;
        std::unique_ptr<ISceneLightInputExtraction> lightExtraction;
        if (auto *provider = Interface<ISceneLightInputProvider>::Get()->GetApi()) {
            auto extraction = provider->BeginExtraction(pending->timeSeconds);
            if (const auto *error = std::get_if<RendererError>(&extraction)) {
                Fail(*error);
                return;
            }
            lightExtraction = std::move(std::get<std::unique_ptr<ISceneLightInputExtraction>>(extraction));
        }
        const bool sceneReady = !closed && UpdateScene(*pending);
        if (!pending)
            return;
        UpdateOutput(*pending);
        const auto active = sceneSession;
        if (sceneReady && produceScene) {
            std::optional<RendererError> error;
            if (active)
                error = active->session->Append(*pending, {scene.GetSceneId(), view, viewport, extent});
            else if (auto *source = Interface<IRuntimeSceneSource>::Get()->GetApi())
                error = source->Append(*pending, {scene.GetSceneId(), view, viewport, extent, host.Get()->GetInfo()});
            if (error) {
                Fail(*error);
                return;
            }
            if (shutdownRequested)
                return;
        }
        // Keep the owned main view's CPU settings while its output is absent.
        std::erase_if(pending->commands, [&](RenderCommand &command) {
            auto *update = std::get_if<UpdateView>(&command);
            if (!update || update->id != view)
                return false;
            viewDescription        = update->desc;
            viewDescription.scene  = scene.GetSceneId();
            viewDescription.output = viewport;
            if (outputState != OutputState::LIVE)
                return true;
            update->desc     = viewDescription;
            update->revision = ++viewRevision;
            return false;
        });
        std::erase_if(pending->extensions, [&](FrameExtensionPayload &extension) {
            for (auto &output : extension.outputs) {
                if (!output.IsValid() || output.index != viewport.index || output.generation > viewport.generation)
                    continue;
                if (outputState != OutputState::LIVE)
                    return true;
                output = viewport;
            }
            return false;
        });
        if (closed) {
            UpdateOutput(*pending);
            if (viewCreated)
                pending->commands.push_back(DestroyView{view});
            if (scene.GetSceneId().IsValid()) {
                if (const auto error = scene.Destroy(*pending)) {
                    Fail(*error);
                    return;
                }
            }
            retiring = true;
        } else if (outputState == OutputState::LIVE && (extent.width != submittedExtent.width || extent.height != submittedExtent.height)) {
            pending->commands.push_back(ResizeViewport{viewport, extent, ++revision});
            submittedExtent = extent;
        }
        auto *extensionSources = SceneRenderExtensionSourceRegistry::Get();
        if (!extensionSources->Empty()) {
            std::vector<SceneExtensionSourceView> extensionViews;
            if (!closed && outputState == OutputState::LIVE && active && active->defaultWorld)
                extensionViews.push_back({active->defaultWorld->GetRuntimeId(), viewport, viewDescription.cameraPosition});
            if (const auto error = extensionSources->Append(*pending, {RUNTIME_SCENE_FEATURE_ID, hostEpoch, host.Get()->GetInfo(),
                                                                       active ? active->resources : nullptr, extensionViews, shaderResources})) {
                Fail(*error);
                return;
            }
        }
        lightExtraction.reset();
        const auto result = host.Get()->TrySubmit(pending);
        if (result.status == PacketSubmitStatus::REJECTED)
            Fail(result.error);
    }

    void AuroraModule::OnWindowResize(const WindowResizeEvent &event)
    {
        if (window && window->GetWinId() == event.winID)
            extent = {event.width, event.height};
    }

    void AuroraModule::OnWindowClose(const NativeWindow *closing)
    {
        if (closing && closing == window) {
            closed         = true;
            desiredSurface = 0;
            desiredSurfaceLease.reset();
            Pump(0, false);
        }
    }

    void AuroraModule::OnSurfaceChanged(const NativeWindow *changed)
    {
        if (!changed || changed != window || closed)
            return;
        desiredSurface      = reinterpret_cast<uintptr_t>(changed->GetNativeHandle());
        desiredSurfaceLease = changed->RetainNativeHandle();
        extent              = {changed->GetWidth(), changed->GetHeight()};
        replaceOutput       = outputState == OutputState::LIVE;
        Pump(0, false);
    }

    void AuroraModule::Shutdown()
    {
        auto *sceneService = Interface<ILauncherSceneSource>::Get();
        if (sceneService->GetApi() == this)
            sceneService->UnRegister();
        sceneSession.reset();
        if (pumping) {
            shutdownRequested = true;
            return;
        }
        const bool active = provider || host.Get();
        Event<IWindowEvent>::DisConnect(this);
        pending.reset();
        host.Shutdown();
        shaderResources = {};
        activeSurfaceLease.reset();
        desiredSurfaceLease.reset();
        scene.OnRendererStopped();
        resetScene = false;
        if (window)
            window->SetCloseDeferred(false);
        window = nullptr;
        if (provider) {
            auto *service = Interface<IRendererProvider>::Get();
            if (service->GetApi() == provider.get())
                service->UnRegister();
            provider.reset();
        }
        started = closed = retiring = false;
        activeSurface = desiredSurface = 0;
        outputState                    = OutputState::ABSENT;
        viewport                       = {0, 1};
        viewCreated = replaceOutput = false;
        viewRevision                = 0;
        viewDescription             = {};
        sequence = revision = 0;
        if (!shaderUsagePath.empty()) {
            if (!ShaderUsageStore::Flush(shaderUsagePath)) {
                LOG_E(TAG, "Failed to write shader usage: %s", shaderUsagePath.c_str());
            }
            ShaderUsageStore::SetEnabled(false);
            ShaderUsageStore::Clear();
            shaderUsagePath.clear();
        }
        if (ownsLocalShaderCache) {
            LogShaderCacheSummary(TAG, "shutdown");
            ShaderCacheService::Get().ShutdownLocalCache();
            ownsLocalShaderCache = false;
        }
        if (streamingCvarsActive) {
            ShutdownTextureStreamingCvars();
            streamingCvarsActive = false;
        }
        if (active)
            LOG_I(TAG, "Renderer host stopped");
    }

} // namespace sky::aurora
