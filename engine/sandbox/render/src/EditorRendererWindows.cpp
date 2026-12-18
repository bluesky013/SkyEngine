//
// Created on 2026/10/17.
//
#include <editor/render/EditorRenderer.h>

#include "EditorFramePacer.h"
#include "EditorPreviewSessions.h"
#include "EditorViewportState.h"

#include <algorithm>
#include <array>
#include <aurora/adaptor/renderer/ISceneLightInputProvider.h>
#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <aurora/adaptor/renderer/SceneAssetSource.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>
#include <aurora/adaptor/renderer/SceneRenderExtensionSourceRegistry.h>
#include <aurora/pipeline/SceneHighlight.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/shader/IShaderCompiler.h>
#include <aurora/shader/ShaderCacheService.h>
#include <aurora/shader/ShaderResolver.h>
#include <cmath>
#include <core/logger/Logger.h>
#include <cstdio>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/resource/SandboxResources.h>
#include <editor/render/SceneOverlayRegistry.h>
#include <editor/render/UiSnapshotProducer.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/platform/PlatformBase.h>
#include <framework/window/NativeWindowManager.h>
#include <framework/world/World.h>
#include <limits>

namespace sky::editor {
    using namespace aurora;
    namespace {
        constexpr const char                                            *UI_FEATURE = "editor.ui";
        constexpr ViewportId                                             CONTENT{0, 1};
        constexpr SceneId                                                SCENE{0, 1};
        constexpr RenderFeatureId                                        SCENE_FEATURE{BuiltinRenderFeatureIndex::EDITOR_SCENE, 1};
        std::variant<RendererError, std::shared_ptr<IFrameGraphFeature>>
        CompileUi(API api, const std::shared_ptr<ShaderLocalCache> &localCache)
        {
            ShaderFileSystem uiFiles;
            if (!uiFiles.AddVirtualFile("aurora/adaptor/Ui.slang", std::string(RenderUiShaderSource()))) {
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Editor UI shader source registration failed"};
            }
            const ShaderVariantSchema emptySchema;
            const auto target = api == API::DX12 ? ShaderTarget::DXIL : api == API::METAL ? ShaderTarget::MSL : ShaderTarget::SPIRV;
            ShaderResolver resolver(nullptr, nullptr, uiFiles, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, localCache);
            RenderTechniqueData code;
            code.backend = api;
            for (const bool vertex : {true, false}) {
                ShaderResolver::Request request;
                request.relativePath = "aurora/adaptor/Ui.slang";
                request.entry        = vertex ? "VSMain" : "FSMain";
                request.stage        = vertex ? ShaderStageFlagBit::VS : ShaderStageFlagBit::FS;
                request.target       = static_cast<uint32_t>(target);
                request.schema       = &emptySchema;
                ShaderCompileResult compiled;
                std::string         error;
                if (!resolver.ResolveShader(request, compiled, &error))
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, std::move(error)};
                if (!MergeShaderReflections(compiled.reflection, code.reflection, error))
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, std::move(error)};
                auto &artifact = vertex ? code.vertex : code.fragment;
                artifact       = std::make_shared<const ShaderStageArtifact>(std::move(compiled));
            }
            code.blend.blendEn  = true;
            code.blend.srcColor = BlendFactor::SRC_ALPHA;
            code.blend.dstColor = BlendFactor::ONE_MINUS_SRC_ALPHA;
            code.blend.srcAlpha = BlendFactor::ONE;
            code.blend.dstAlpha = BlendFactor::ONE_MINUS_SRC_ALPHA;
            return CreateUiRenderFeature(Name(UI_FEATURE), std::move(code));
        }
    } // namespace
    EditorRenderer::Surface::Surface(uint32_t id) : id(id), output(std::make_unique<EditorViewportState>(id + 1))
    {
    }
    EditorRenderer::Surface::~Surface() = default;
    bool EditorRenderer::ConfigureGpuProfiling(uint32_t warmupFrames, uint32_t sampleFrames, bool enableValidation)
    {
        if (gpuProfile.initAttempted || host.Get() || started || warmupFrames > 10000 || !sampleFrames || sampleFrames > 10000) {
            FailGpuProfile("Configure before Init with warmup in [0,10000] and samples in [1,10000]");
            return false;
        }
        gpuProfile                  = {};
        gpuProfile.warmupFrames     = warmupFrames;
        gpuProfile.sampleFrames     = sampleFrames;
        gpuProfile.enableValidation = enableValidation;
        return true;
    }
    bool EditorRenderer::Init(const std::string &, uint32_t, uint32_t, API api, bool preview, VulkanConfig vulkan, FileSystemPtr shaderBundle)
    {
        if (host.Get())
            return false;
        gpuProfile.initAttempted = true;
        auto *provider           = Interface<IRendererProvider>::Get()->GetApi();
        if (!provider) {
            Fail({RendererErrorCode::NOT_READY, "Editor requires provider-only Aurora.Render"});
            return false;
        }
        RendererInitInfo init;
        const auto [defaultPrepare, defaultEncode] = aurora::ResolveDefaultRendererWorkers();
        init.prepareWorkers                        = prepareWorkersOverride.value_or(defaultPrepare);
        init.encodeWorkers                         = encodeWorkersOverride.value_or(defaultEncode);
        init.transientAliasingMode                 = aliasingModeOverride.value_or(aurora::TransientAliasingMode::HEAP);
        // Large streamed worlds with multi-cascade CSM easily exceed smaller descriptor budgets.
        init.resourceDescriptors                   = resourceDescriptorsOverride.value_or(16384u);
        init.samplerDescriptors                    = samplerDescriptorsOverride.value_or(2048u);
        init.descriptorSets                        = descriptorSetsOverride.value_or(8192u);
        init.maxUploadBytesPerFrame                = 32ull * 1024 * 1024;
        init.backend                               = api;
        init.vulkan                                = vulkan;
#if SKY_ENABLE_GPU_VALIDATION
        init.enableValidation = true;
#endif
        if (gpuProfile.sampleFrames) {
            init.gpuProfiling     = true;
            init.enableValidation = gpuProfile.enableValidation;
        }
        if (auto error = host.Init(*provider, init)) {
            Fail(*error);
            Shutdown();
            return false;
        }
        if (!ShaderCacheService::Get().GetDefaultLocalCache()) {
            ownsLocalShaderCache = ConfigureHostDevelopmentShaderCache(shaderCacheConfig);
        }
        const auto localCache = ShaderCacheService::Get().GetDefaultLocalCache();
        auto       compiled   = CompileUi(host.Get()->GetInfo().backend, localCache);
        if (const auto *error = std::get_if<RendererError>(&compiled)) {
            Fail(*error);
            Shutdown();
            return false;
        }
        feature           = std::move(std::get<std::shared_ptr<IFrameGraphFeature>>(compiled));
        const auto bundle = shaderBundle ? std::move(shaderBundle) : Platform::Get()->GetBundleFileSystem();
        if (!bundle) {
            Fail({RendererErrorCode::NOT_READY, "Editor shader bundle is unavailable"});
            Shutdown();
            return false;
        }
        auto resources = LoadShaderResources(*bundle, host.Get()->GetInfo().backend, ShaderResourceMode::DEVELOPMENT, localCache);
        if (const auto *error = std::get_if<std::string>(&resources)) {
            Fail({RendererErrorCode::INVALID_ARGUMENT, *error});
            Shutdown();
            return false;
        }
        shaderResources  = std::move(std::get<ShaderResources>(resources));
        auto sceneSource = CreateSceneAssetSource(shaderResources, {}, {}, SceneMaterialCompilation::Asynchronous);
        if (!sceneSource) {
            Fail({.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene asset source creation failed"});
            Shutdown();
            return false;
        }
        sceneResources = std::move(sceneSource);
        sceneBridge    = std::make_unique<RenderSceneBridge>(host.Get()->GetInfo(), sceneResources);
        sceneBridge->EnableGeometrySnapshots(true);
        textures = std::make_unique<UiSnapshotProducer>(host.Get()->GetInfo().deviceEpoch);
        if (AssetPreviewProviderRegistry::Get()->GetProvider()) {
            Fail({RendererErrorCode::NOT_READY, "An editor preview host is already registered"});
            Shutdown();
            return false;
        }
        auto previewSource = CreateSceneAssetSource(
            shaderResources, [](const Uuid &id) { return AssetManager::Get()->LoadAsset(id, AssetLoadPolicy::ProductsOnly); },
            {}, SceneMaterialCompilation::Asynchronous);
        previewSessions = std::make_unique<EditorPreviewSessions>(host.Get()->GetInfo(), std::move(previewSource), *textures, [this] {
            if (nextViewportId == UINT32_MAX || surfaces.size() + previewSessions->Count() >= 63)
                return ViewportId{};
            return ViewportId{nextViewportId++, 1};
        });
        if (!AssetPreviewProviderRegistry::Get()->SetProvider(previewSessions.get()))
            LOG_W("EditorRender", "Preview ground defaults could not be applied");
#if defined(SKY_BUILD_FREETYPE)
        if (freeTypeFont.LoadFont(SandboxResources::Resolve("fonts/OpenSans-Regular.ttf")) && freeTypeFont.IsReady())
            textSystem = std::make_unique<ui::UITextSystem>(&freeTypeFont, textures.get(), 256);
        else
#endif
            textSystem = std::make_unique<ui::UITextSystem>(&builtinFont, textures.get(), 128);
        withPreview = preview;
        LOG_I("EditorRender", "Single renderer initialized; UI production stays on the host thread");
        return true;
    }
    bool EditorRenderer::SetSceneResources(std::shared_ptr<aurora::ISceneResourceSource> source)
    {
        if (started || sceneWorldBound || !host.Get() || !source || !previewSessions || !previewSessions->SetResources(source))
            return false;
        viewportPicker->Reset();
        sceneResources = std::move(source);
        sceneBridge    = std::make_unique<aurora::RenderSceneBridge>(host.Get()->GetInfo(), sceneResources);
        sceneBridge->EnableGeometrySnapshots(true);
        return true;
    }
    void EditorRenderer::Start()
    {
        if (!host.Get() || started)
            return;
        ++extensionEpoch;
        auto *window = NativeWindowManager::Get()->GetMainWindow();
        if (!window) {
            Fail({RendererErrorCode::NOT_READY, "Editor main window is unavailable"});
            return;
        }
        auto surface      = std::make_unique<Surface>(0);
        surface->window   = window;
        surface->extent   = {window->GetWidth(), window->GetHeight()};
        surface->dpiScale = window->GetDpiScale();
        window->SetCloseDeferred(true);
        Event<IWindowEvent>::Connect(window, this);
        surfaces.insert(surfaces.begin(), std::move(surface));
        pending           = std::make_unique<FramePacket>();
        pending->sequence = ++sequence;
        pending->featureCommands.push_back(RegisterRenderFeature{{BuiltinRenderFeatureIndex::EDITOR_UI, 1}, Name(UI_FEATURE), feature});
        if (const auto error = RegisterScenePass(*pending, SCENE_FEATURE, shaderResources)) {
            Fail(*error);
            return;
        }
        if (auto error = scene.Create(*pending, SCENE, {Name("editor")})) {
            Fail(*error);
            return;
        }
        pending->commands.push_back(CreateViewport{CONTENT, {ViewportKind::OFFSCREEN, sceneExtent}});
        submittedSceneExtent = sceneExtent;
        ViewDesc view;
        view.scene  = SCENE;
        view.output = CONTENT;
        pending->commands.push_back(CreateView{{0, 1}, view});
        started = true;
        if (IsGpuProfileActive())
            gpuProfile.lastProgress = std::chrono::steady_clock::now();
        if (withPreview)
            CreateSurface("SkyEngine Preview", 0, 0, 320, 180);
    }
    bool EditorRenderer::Submit()
    {
        if (!pending)
            return true;
        const auto submittedSequence = pending->sequence;
        const auto result            = framePacer->TrySubmit(*host.Get(), pending);
        if (result.status == PacketSubmitStatus::ACCEPTED && gpuProfile.pending && gpuProfile.pending->sequence == submittedSequence) {
            if (IsGpuProfileActive())
                gpuProfile.submitted.push_back(*gpuProfile.pending);
            gpuProfile.pending.reset();
        }
        if (result.status == PacketSubmitStatus::REJECTED)
            Fail(result.error);
        return result.status == PacketSubmitStatus::ACCEPTED;
    }
    void EditorRenderer::FailGpuProfile(const std::string &message)
    {
        if (gpuProfile.failed || gpuProfile.complete)
            return;
        gpuProfile.failed = true;
        gpuProfile.pending.reset();
        gpuProfile.submitted.clear();
        LOG_E("EditorRender", "EDITOR_GPU_ERROR completed=%u validation=%u reason=%s", gpuProfile.completedFrames,
              gpuProfile.enableValidation ? 1u : 0u, message.c_str());
        std::fflush(stdout);
    }
    void EditorRenderer::ObserveGpuProfile(const RendererEvent &event)
    {
        if (!IsGpuProfileActive())
            return;
        if (const auto *failure = std::get_if<ScenePrepareFailed>(&event); failure && failure->scene == SCENE) {
            Fail(failure->error);
            return;
        }
        if (const auto *failure = std::get_if<ViewportFailed>(&event); failure && failure->viewport == CONTENT) {
            Fail(failure->error);
            return;
        }
        if (std::holds_alternative<RendererStopped>(event)) {
            FailGpuProfile("Renderer stopped before all requested GPU frames completed");
            return;
        }
        const auto *completed = std::get_if<FrameCompleted>(&event);
        if (!completed)
            return;
        const auto found = std::find_if(gpuProfile.submitted.begin(), gpuProfile.submitted.end(),
                                        [&](const auto &frame) { return frame.sequence == completed->sequence; });
        if (found == gpuProfile.submitted.end())
            return;
        const auto extent = found->extent;
        gpuProfile.submitted.erase(found);
        if (!completed->submissionSerial)
            return;
        if (const auto *error = std::get_if<FrameError>(&completed->gpuProfile)) {
            Fail({RendererErrorCode::INTERNAL_ERROR, "GPU profiling failed: " + error->message});
            return;
        }
        const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile);
        if (!profile) {
            Fail({RendererErrorCode::INTERNAL_ERROR, "GPU submission completed without requested timestamps"});
            return;
        }
        if (std::none_of(profile->intervals.begin(), profile->intervals.end(), [](const auto &interval) { return interval.label == "scene.opaque"; }))
            return;
        if (!std::isfinite(profile->totalMilliseconds) || profile->totalMilliseconds <= 0 ||
            std::any_of(profile->intervals.begin(), profile->intervals.end(),
                        [](const auto &interval) { return !std::isfinite(interval.milliseconds) || interval.milliseconds < 0; })) {
            Fail({RendererErrorCode::INTERNAL_ERROR, "GPU timestamps contain invalid durations"});
            return;
        }
        const bool  warmup               = gpuProfile.completedFrames < gpuProfile.warmupFrames;
        const auto *phase                = warmup ? "warmup" : "sample";
        const auto  index                = gpuProfile.completedFrames + 1 - (warmup ? 0 : gpuProfile.warmupFrames);
        const auto  sequence             = static_cast<unsigned long long>(completed->sequence);
        const auto  serial               = static_cast<unsigned long long>(completed->submissionSerial);
        const auto  hostUnixMilliseconds = static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
        LOG_I(
            "EditorRender",
            "EDITOR_GPU_FRAME phase=%s index=%u sequence=%llu submissionSerial=%llu width=%u height=%u validation=%u total_ms=%.9f host_unix_ms=%lld",
            phase, index, sequence, serial, extent.width, extent.height, gpuProfile.enableValidation ? 1u : 0u, profile->totalMilliseconds,
            hostUnixMilliseconds);
        for (const auto &interval : profile->intervals)
            LOG_I("EditorRender",
                  "EDITOR_GPU_PASS phase=%s index=%u sequence=%llu submissionSerial=%llu width=%u height=%u pass=%u label=\"%s\" ms=%.9f", phase,
                  index, sequence, serial, extent.width, extent.height, interval.pass, interval.label.c_str(), interval.milliseconds);
        ++gpuProfile.completedFrames;
        gpuProfile.lastProgress = std::chrono::steady_clock::now();
        if (gpuProfile.completedFrames == gpuProfile.warmupFrames + gpuProfile.sampleFrames) {
            gpuProfile.complete = true;
            gpuProfile.pending.reset();
            gpuProfile.submitted.clear();
            LOG_I("EditorRender",
                  "EDITOR_GPU_COMPLETE warmup=%u samples=%u sequence=%llu submissionSerial=%llu width=%u height=%u validation=%u host_unix_ms=%lld",
                  gpuProfile.warmupFrames, gpuProfile.sampleFrames, sequence, serial, extent.width, extent.height,
                  gpuProfile.enableValidation ? 1u : 0u, hostUnixMilliseconds);
        }
        if (gpuProfile.completedFrames == 1 || gpuProfile.completedFrames % 60 == 0 || gpuProfile.complete)
            std::fflush(stdout);
    }
    void EditorRenderer::Poll()
    {
        std::array<RendererEvent, 64> events;
        size_t                        count = 0;
        std::vector<std::string>      closed;
        while ((count = host.Get()->PollEvents(events)) != 0) {
            for (const auto &event : std::span(events).first(count)) {
                framePacer->OnEvent(event);
                scene.OnEvent(event);
                if (sceneBridge)
                    sceneBridge->OnEvent(event);
                SceneOverlayRegistry::Get()->OnEvent(event);
                if (previewSessions)
                    previewSessions->OnEvent(event);
                if (const auto *failure = std::get_if<RendererFailure>(&event))
                    Fail(failure->error);
                ObserveGpuProfile(event);
                if (const auto *pixels = std::get_if<ViewportReadback>(&event); pixels && readback) {
                    LOG_I("EditorRender", "scene readback delivered (%ux%u)", pixels->extent.width, pixels->extent.height);
                    readback(*pixels);
                }
                if (const auto *failure = std::get_if<ViewportFailed>(&event))
                    for (const auto &surface : surfaces)
                        if (surface->output->OnFailure(*failure))
                            LOG_W("EditorRender", "Viewport %u unavailable: %s", failure->viewport.index, failure->error.message.c_str());
                if (const auto *failure = std::get_if<ResourceStateChanged>(&event); failure && failure->state == RenderResourceState::FAILED)
                    LOG_W("EditorRender", "Resource unavailable: %s", failure->error.message.c_str());
                if (const auto *destroyed = std::get_if<ViewportDestroyed>(&event)) {
                    std::erase_if(surfaces, [&](const auto &surface) {
                        if (!surface->output->IsRetiring() || surface->output->Output() != destroyed->viewport)
                            return false;
                        if (const auto error = surface->output->OnDestroyed(*destroyed, surface->closed))
                            Fail(*error);
                        if (!surface->closed)
                            return false;
                        if (!surface->closeNotified && !surface->panelId.empty())
                            closed.push_back(surface->panelId);
                        Event<IWindowEvent>::DisConnect(surface->window, this);
                        surface->window->SetCloseDeferred(false);
                        return true;
                    });
                }
                if (rendererEventObserver)
                    rendererEventObserver(event);
            }
        }
        for (const auto &panel : closed)
            if (surfaceClosed)
                surfaceClosed(panel);
    }
    void EditorRenderer::Tick(float delta)
    {
        if (!started || !host.Get())
            return;
        Poll();
        const auto profileTimeout = std::chrono::seconds(gpuProfile.completedFrames ? 120 : 600);
        if (IsGpuProfileActive() && std::chrono::steady_clock::now() - gpuProfile.lastProgress > profileTimeout) {
            Fail({RendererErrorCode::NOT_READY, gpuProfile.completedFrames ? "GPU profiling made no completed World-frame progress for 120 seconds"
                                                                           : "GPU profiling received no completed World frame within 600 seconds"});
            return;
        }
        if (host.Get()->GetState() != RendererState::RUNNING)
            return;
        constexpr double kMaxFloatSeconds = static_cast<double>(std::numeric_limits<float>::max());
        // Accumulate sanitized delta before pacing early-returns so elapsed time never drifts.
        const double safeDelta = (std::isfinite(delta) && delta > 0.f) ? static_cast<double>(delta) : 0.0;
        pendingDeltaSeconds =
            (safeDelta <= kMaxFloatSeconds - pendingDeltaSeconds) ? (pendingDeltaSeconds + safeDelta) : kMaxFloatSeconds;
        if (!Submit() || !framePacer->CanBuild())
            return;
        const double step = std::min(pendingDeltaSeconds, kMaxFloatSeconds - elapsedSeconds);
        elapsedSeconds += step;
        const float frameDelta = static_cast<float>(step);
        pendingDeltaSeconds    = 0.0;
        pending                = std::make_unique<FramePacket>();
        pending->sequence      = ++sequence;
        pending->timeSeconds   = elapsedSeconds;
        pending->deltaSeconds  = frameDelta;
        std::unique_ptr<ISceneLightInputExtraction> lightExtraction;
        if (auto *provider = Interface<ISceneLightInputProvider>::Get()->GetApi()) {
            auto extraction = provider->BeginExtraction(pending->timeSeconds);
            if (const auto *error = std::get_if<RendererError>(&extraction)) {
                Fail(*error);
                return;
            }
            lightExtraction = std::move(std::get<std::unique_ptr<ISceneLightInputExtraction>>(extraction));
        }
        std::vector<std::string> closed;
        for (auto &surface : surfaces) {
            if (surface->closed && !surface->closeNotified) {
                surface->closeNotified = true;
                closed.push_back(surface->panelId);
            }
            const bool   created = surface->output->IsCreated();
            ViewportDesc desc{ViewportKind::NATIVE_WINDOW, surface->extent, PixelFormat::BGRA8_UNORM,
                              reinterpret_cast<uintptr_t>(surface->window->GetNativeHandle())};
            if (!surface->output->Prepare(*pending, desc, surface->closed, surface->window->RetainNativeHandle()))
                continue;
            if (!created) {
                surface->revision        = 0;
                surface->submittedExtent = surface->extent;
            } else if (surface->extent.width != surface->submittedExtent.width || surface->extent.height != surface->submittedExtent.height) {
                pending->commands.push_back(ResizeViewport{surface->output->Output(), surface->extent, ++surface->revision});
                surface->submittedExtent = surface->extent;
            }
            if (!surface->extent.width || !surface->extent.height)
                continue;
            surface->paint.Begin({0, 0, float(surface->extent.width), float(surface->extent.height)});
            if (withPreview && surface->panelId == "SkyEngine Preview")
                surface->paint.AddTexturedQuad({0, 0, float(surface->extent.width), float(surface->extent.height)}, {0, 0, 1, 1}, 1, 0xFFFFFFFF);
            else if (guiSource)
                guiSource(surface->id, surface->paint, surface->extent.width, surface->extent.height);
        }
        if (sceneExtent.width != submittedSceneExtent.width || sceneExtent.height != submittedSceneExtent.height) {
            pending->commands.push_back(ResizeViewport{CONTENT, sceneExtent, ++sceneRevision});
            submittedSceneExtent = sceneExtent;
        }
        if (sceneBridge && !sceneSource) {
            if (const auto error = sceneBridge->Append(*pending, SCENE, CONTENT)) {
                Fail(*error);
                return;
            }
            viewportPicker->Prepare(sceneBridge->GeometrySnapshot(), pickContext);
            if (!selectedActors.empty()) {
                const auto entities = sceneBridge->Entities(selectedActors, true);
                if (!entities.empty()) {
                    const auto color = [](uint32_t value) {
                        return Vector4{float(value & 255) / 255.f, float((value >> 8) & 255) / 255.f, float((value >> 16) & 255) / 255.f,
                                       float(value >> 24) / 255.f};
                    };
                    pending->extensions.push_back(SceneHighlightInput(
                        Name("aurora.scene"), CONTENT, entities,
                        {color(selectionStyle.visible), color(selectionStyle.occluded), std::clamp(selectionStyle.width, 1.f, 4.f)}));
                }
            }
            const auto &issues  = sceneBridge->GetIssues();
            const auto  message = issues.empty() ? std::string{} : issues.front().message;
            if (!message.empty() && message != sceneIssue)
                LOG_W("EditorRender", "Scene input: %s", message.c_str());
            sceneIssue = message;
            ViewDesc view;
            view.scene          = SCENE;
            view.output         = CONTENT;
            view.cameraPosition = {0, 0, 5};
            view.view.v[14]     = -5;
            std::fill(std::begin(view.projection.v), std::end(view.projection.v), 0.f);
            view.projection.v[0]  = 2.4142136f * float(sceneExtent.height) / float(sceneExtent.width);
            view.projection.v[5]  = 2.4142136f;
            view.projection.v[10] = -1.0001f;
            view.projection.v[11] = -1;
            view.projection.v[14] = -.10001f;
            const auto applyCamera = [&](const EditorCamera &cam) {
                view.cameraPosition   = cam.position;
                const auto matrix     = cam.View();
                const auto projection = cam.Projection(float(sceneExtent.width) / float(sceneExtent.height));
                std::copy(std::begin(matrix.v), std::end(matrix.v), view.view.v);
                std::copy(std::begin(projection.v), std::end(projection.v), view.projection.v);
            };
            if (editorCamera) {
                applyCamera(*editorCamera);
            } else if (auto camera = sceneBridge->Camera(SCENE, CONTENT, sceneExtent)) {
                view = *camera;
            } else if (fallbackCamera) {
                applyCamera(*fallbackCamera);
            }
            pending->commands.push_back(UpdateView{{0, 1}, view, ++viewRevision});
        }
        if (sceneSource)
            sceneSource(*pending, scene.GetSceneId());
        if (!sceneSource)
            SceneOverlayRegistry::Get()->Append(*pending, scene.GetSceneId(), EditorWorldContext::Get()->GetWorld(), host.Get()->GetInfo(),
                                                sceneResources);
        if (previewSessions) {
            if (const auto error = previewSessions->Append(*pending)) {
                Fail(*error);
                return;
            }
        }
        std::vector<SceneExtensionRetirement> retirements;
        SceneExtensionRetirementQueue::Get()->Drain(retirements);
        for (const auto &retirement : retirements)
            if (retirement.scene == SCENE_FEATURE)
                pending->featureCommands.push_back(RetireSceneExtension{retirement.extension, retirement.scene});
        auto *extensionSources = SceneRenderExtensionSourceRegistry::Get();
        if (!extensionSources->Empty()) {
            std::vector<SceneExtensionSourceView> extensionViews;
            const auto                           *world = EditorWorldContext::Get()->GetWorld();
            if (!sceneSource && world) {
                for (const auto &command : pending->commands)
                    if (const auto *update = std::get_if<UpdateView>(&command); update && update->desc.output == CONTENT)
                        extensionViews.push_back({world->GetRuntimeId(), CONTENT, update->desc.cameraPosition});
            }
            if (previewSessions)
                previewSessions->CollectExtensionViews(extensionViews);
            if (const auto error = extensionSources->Append(
                    *pending, {SCENE_FEATURE, extensionEpoch, host.Get()->GetInfo(), sceneResources, extensionViews, shaderResources})) {
                Fail(*error);
                return;
            }
        }
        lightExtraction.reset();
        // All windows finish glyph generation before snapshots select the final atlas revision.
        for (const auto &surface : surfaces) {
            if (surface->closed || surface->output->IsRetiring() || !surface->extent.width || !surface->extent.height)
                continue;
            auto snapshot = textures->Snapshot(Name(UI_FEATURE), surface->output->Output(), surface->extent, surface->paint.GetDrawData(),
                                               {CONTENT, sceneRevision});
            if (const auto *error = std::get_if<RendererError>(&snapshot)) {
                Fail(*error);
                return;
            }
            pending->extensions.push_back(std::move(std::get<FrameExtensionPayload>(snapshot)));
        }
        textures->Flush(*pending);
        if (sceneReadbackRequested) {
            pending->readbacks.push_back(CONTENT);
            sceneReadbackRequested = false;
            LOG_I("EditorRender", "scene readback queued (packet %llu)", static_cast<unsigned long long>(pending->sequence));
        }
        if (IsGpuProfileActive() && sceneWorldBound && sceneBridge && !sceneSource)
            gpuProfile.pending = GpuProfileFrame{pending->sequence, sceneExtent};
        Submit();
        std::erase_if(surfaces, [&](const auto &surface) {
            if (!surface->closed || surface->output->IsCreated())
                return false;
            Event<IWindowEvent>::DisConnect(surface->window, this);
            surface->window->SetCloseDeferred(false);
            return true;
        });
        for (const auto &panel : closed)
            if (surfaceClosed && !panel.empty())
                surfaceClosed(panel);
    }
    void EditorRenderer::Fail(const RendererError &error)
    {
        if (IsGpuProfileActive())
            FailGpuProfile(error.message);
        LOG_E("EditorRender", "%s", error.message.c_str());
        if (host.Get())
            host.Get()->RequestShutdown();
        if (auto *system = Interface<ISystemNotify>::Get()->GetApi())
            system->SetExit();
    }
    void EditorRenderer::SetWorld(World *world)
    {
        if (sceneBridge) {
            sceneWorldBound = world != nullptr;
            sceneBridge->SetWorld(world);
        }
    }
    std::optional<Vector3> EditorRenderer::GetActiveCameraPosition() const
    {
        if (editorCamera)
            return editorCamera->position;
        if (sceneWorldBound && sceneBridge) {
            if (const auto camera = sceneBridge->Camera(scene.GetSceneId(), {0, 1}, sceneExtent))
                return camera->cameraPosition;
        }
        if (fallbackCamera)
            return fallbackCamera->position;
        return std::nullopt;
    }
    uint64_t EditorRenderer::LastSceneBridgeEvaluatedActors() const
    {
        return sceneBridge ? sceneBridge->LastAppendEvaluatedActorCount() : 0u;
    }
    std::string EditorRenderer::GetScenePreparationStatus() const
    {
        if (!sceneWorldBound || !sceneBridge)
            return {};
        if (!sceneIssue.empty())
            return "Scene resource preparation failed: " + sceneIssue;
        const auto snapshot = sceneBridge->GeometrySnapshot();
        if (!snapshot)
            return "Preparing scene resources";
        bool pending = false;
        for (const auto &instance : snapshot->instances) {
            if (instance.state == SceneGeometryState::ERROR || instance.state == SceneGeometryState::UNSUPPORTED)
                return "Scene resource unavailable: " + instance.message;
            pending |= instance.state == SceneGeometryState::PENDING;
        }
        return pending ? "Preparing scene resources" : "";
    }
    void EditorRenderer::SetSceneExtent(Extent2D extent)
    {
        if (extent.width && extent.height && extent.width <= 4096 && extent.height <= 4096)
            sceneExtent = extent;
    }
    void EditorRenderer::Shutdown()
    {
        if (IsGpuProfileActive())
            FailGpuProfile("Editor shutdown before all requested GPU frames completed");
        started               = false;
        rendererEventObserver = {};
        for (const auto &surface : surfaces)
            Event<IWindowEvent>::DisConnect(surface->window, this);
        guiSource   = {};
        sceneSource = {};
        pending.reset();
        host.Shutdown();
        SceneOverlayRegistry::Get()->OnRendererStopped();
        if (previewSessions) {
            if (AssetPreviewProviderRegistry::Get()->GetProvider() == previewSessions.get())
                AssetPreviewProviderRegistry::Get()->SetProvider(nullptr);
            previewSessions->OnRendererStopped();
            previewSessions.reset();
        }
        framePacer->Reset();
        viewportPicker->Reset();
        sceneBridge.reset();
        sceneResources.reset();
        sceneWorldBound = false;
        shaderResources = {};
        if (ownsLocalShaderCache) {
            LogShaderCacheSummary("EditorRender", "shutdown");
            ShaderCacheService::Get().ShutdownLocalCache();
            ownsLocalShaderCache = false;
        }
        scene.OnRendererStopped();
        feature.reset();
        textSystem.reset();
        textures.reset();
        for (auto &surface : surfaces)
            surface->window->SetCloseDeferred(false);
        surfaces.clear();
        sequence            = 0;
        elapsedSeconds      = 0.0;
        pendingDeltaSeconds = 0.0;
        nextSurfaceId  = 1;
        nextViewportId = 1024;
        sceneRevision = viewRevision = 0;
        sceneIssue.clear();
    }
    uint32_t EditorRenderer::CreateSurface(const std::string &panel, int x, int y, uint32_t width, uint32_t height)
    {
        if (!host.Get() || !width || !height || surfaces.size() + (previewSessions ? previewSessions->Count() : 0) >= 63 ||
            nextSurfaceId == UINT32_MAX - 1)
            return 0;
        auto surface     = std::make_unique<Surface>(nextSurfaceId++);
        surface->panelId = panel;
        const auto name  = "SkyEnginePanel" + std::to_string(surface->id);
        surface->owned.reset(NativeWindow::Create({width, height, name.c_str(), panel.c_str(), nullptr}));
        if (!surface->owned)
            return 0;
        surface->window = surface->owned.get();
        surface->window->SetPosition(x, y);
        surface->window->SetCloseDeferred(true);
        surface->extent   = {surface->window->GetWidth(), surface->window->GetHeight()};
        surface->dpiScale = surface->window->GetDpiScale();
        Event<IWindowEvent>::Connect(surface->window, this);
        const auto id = surface->id;
        surfaces.push_back(std::move(surface));
        return id;
    }
    void EditorRenderer::DestroySurface(uint32_t id)
    {
        for (auto &surface : surfaces)
            if (surface->id == id)
                surface->closed = true;
    }
    uint32_t EditorRenderer::SurfaceIdForWindow(const NativeWindow *window) const
    {
        for (const auto &surface : surfaces)
            if (surface->window == window)
                return surface->id;
        return 0;
    }
    float EditorRenderer::SurfaceDpiScale(uint32_t id) const
    {
        for (const auto &surface : surfaces)
            if (surface->id == id)
                return surface->dpiScale;
        return 1;
    }
    void EditorRenderer::OnWindowClose(const NativeWindow *window)
    {
        for (auto &surface : surfaces)
            if (surface->window == window && (!surfaceCloseGuard || surfaceCloseGuard(surface->id)))
                surface->closed = true;
    }
    void EditorRenderer::OnWindowMove(const WindowMoveEvent &event)
    {
        for (const auto &surface : surfaces)
            if (surface->window->GetWinId() == event.winID && surface->id && surfaceGeometryChanged)
                surfaceGeometryChanged(surface->panelId, float(event.x), float(event.y), float(surface->extent.width), float(surface->extent.height));
    }
    void EditorRenderer::OnWindowResize(const WindowResizeEvent &event)
    {
        for (auto &surface : surfaces)
            if (surface->window->GetWinId() == event.winID) {
                surface->extent = {event.width, event.height};
                if (surface->id && surfaceGeometryChanged) {
                    int32_t x = 0, y = 0;
                    surface->window->GetPosition(x, y);
                    surfaceGeometryChanged(surface->panelId, float(x), float(y), float(event.width), float(event.height));
                }
            }
    }
} // namespace sky::editor
