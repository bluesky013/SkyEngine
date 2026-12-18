//
// Created on 2026/09/21.
//
// Thin editor module: delegates to the editor-owned renderer (EditorRender).
// Runs in hub mode (Project Manager) when no `--project` is given.
//

#include <editor/sandbox/SandboxModule.h>

#include "ScreenshotWriter.h"
#include <content/editor/WorldEditorState.h>
#include <editor/shell/SceneViewport.h>
#include <editor/widgets/ReflectedFormView.h>

#include <editor/sandbox/UiIconBuilder.h>

#include <charconv>
#include <core/cmdline/CmdParser.h>
#include <core/file/FileUtil.h>
#include <core/logger/Logger.h>
#include <cstdlib>
#include <editor/core/EditorCore.h>
#include <editor/core/actor/EditorActorCreation.h>
#include <editor/core/asset/AssetCookService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/asset/EditorAssetEditor.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/layout/LayoutPersistence.h>
#include <editor/core/preferences/ProjectEditorSettings.h>
#include <editor/core/property/ReflectionDemoTypes.h>
#include <editor/ui/UiTheme.h>
#include <framework/application/ModuleManager.h>

#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/platform/PlatformBase.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/window/NativeWindowManager.h>
#include <framework/world/WorldStreaming.h>

#include <core/file/FileSystem.h>
#include <rapidjson/document.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>

static const char *TAG = "SandboxModule";

namespace sky::editor {

    namespace {
        std::string DefaultProjectsDirectory()
        {
            std::string base = sky::Platform::Get() != nullptr ? sky::Platform::Get()->GetUserConfigPath() : std::string{};
            if (base.empty()) {
                base = ".";
            }
            return (std::filesystem::path(base) / "skyengine" / "projects").string();
        }

        sky::aurora::API ParseApi(const std::string &name)
        {
            if (name == "vulkan" || name == "vk") {
                return sky::aurora::API::VULKAN;
            }
            if (name == "dx12" || name == "d3d12") {
                return sky::aurora::API::DX12;
            }
            if (name == "metal") {
                return sky::aurora::API::METAL;
            }
            return sky::aurora::API::DEFAULT;
        }

        const char *ApiName(sky::aurora::API api)
        {
            switch (api) {
            case sky::aurora::API::VULKAN: return "Vulkan";
            case sky::aurora::API::DX12: return "DX12";
            case sky::aurora::API::METAL: return "Metal";
            default: return "Auto";
            }
        }

        sky::aurora::API ParseApiArgs(const sky::StartArguments &args)
        {
            if (args.args.empty()) {
                return sky::aurora::API::DEFAULT;
            }
            sky::CmdOptions options("SandboxEditor", "SkyEngine Editor");
            options.allow_unrecognised_options();
            options.add_options()("r,rhi", "RHI Type", sky::CmdValue<std::string>());

            auto result = options.parse(static_cast<int32_t>(args.args.size()), args.args.data());
            if (result.count("rhi") != 0u) {
                return ParseApi(result["rhi"].as<std::string>());
            }
            return sky::aurora::API::DEFAULT;
        }

        std::string ParseProjectArg(const sky::StartArguments &args)
        {
            if (args.args.empty()) {
                return {};
            }
            sky::CmdOptions options("SandboxEditor", "SkyEngine Editor");
            options.allow_unrecognised_options();
            options.add_options()("p,project", "Project (.skyproj)", sky::CmdValue<std::string>());

            auto result = options.parse(static_cast<int32_t>(args.args.size()), args.args.data());
            if (result.count("project") != 0u) {
                return result["project"].as<std::string>();
            }
            return {};
        }

        // Dev/automation entry: `--world <path> --play` opens a world and enters PIE
        // without touching the UI; `--screenshot` captures the scene viewport.
        struct StartupOptions {
            std::string world;
            std::string asset;
            std::string screenshot;
            std::string cameraTour;
            std::string cameraTourOut;
            uint32_t    screenshotFrame      = 60;
            uint32_t    gpuProfileFrames     = 0;
            uint32_t    gpuProfileWarmup     = 120;
            bool        play                 = false;
            bool        quitAfterScreenshot  = false;
            bool        quitAfterGpuProfile  = false;
            bool        quitAfterCameraTour  = false;
            bool        gpuProfileValidation = false;
            bool        valid                = true;
            std::string error;
            std::optional<uint32_t>                     prepareWorkers;
            std::optional<uint32_t>                     encodeWorkers;
            std::optional<aurora::TransientAliasingMode> aliasingMode;
            std::optional<uint32_t>                     resourceDescriptors;
            std::optional<uint32_t>                     samplerDescriptors;
            std::optional<uint32_t>                     descriptorSets;
        };

        StartupOptions ParseStartupOptions(const sky::StartArguments &args)
        {
            StartupOptions startup;
            if (args.args.empty()) {
                return startup;
            }
            sky::CmdOptions options("SandboxEditor", "SkyEngine Editor");
            options.allow_unrecognised_options();
            options.add_options()("w,world", "World (.world) to open on startup", sky::CmdValue<std::string>());
            options.add_options()("asset", "Asset UUID to open on startup", sky::CmdValue<std::string>());
            options.add_options()("screenshot", "Write the scene viewport to a .png", sky::CmdValue<std::string>());
            options.add_options()("screenshot-frame", "Completed render frames before --screenshot", sky::CmdValue<std::string>());
            options.add_options()("quit-after-screenshot", "Exit after screenshot completion or timeout");
            options.add_options()("gpu-profile-frames", "Completed scene frames to measure", sky::CmdValue<std::string>());
            options.add_options()("gpu-profile-warmup", "Completed scene frames before GPU measurement", sky::CmdValue<std::string>());
            options.add_options()("gpu-profile-validation", "Enable native validation during GPU measurement");
            options.add_options()("quit-after-gpu-profile", "Exit after GPU measurement completes or fails");
            options.add_options()("camera-tour", "JSON waypoint file for automated viewport roaming benchmark", sky::CmdValue<std::string>());
            options.add_options()("camera-tour-out", "Directory for per-waypoint camera tour screenshots", sky::CmdValue<std::string>());
            options.add_options()("quit-after-camera-tour", "Exit after camera tour completes");

            auto result = options.parse(static_cast<int32_t>(args.args.size()), args.args.data());
            if (result.count("world") != 0u) {
                startup.world = result["world"].as<std::string>();
            }
            if (result.count("asset") != 0u) {
                startup.asset = result["asset"].as<std::string>();
            }
            if (result.count("screenshot") != 0u) {
                startup.screenshot = result["screenshot"].as<std::string>();
            }
            if (result.count("camera-tour") != 0u) {
                startup.cameraTour = result["camera-tour"].as<std::string>();
            }
            if (result.count("camera-tour-out") != 0u) {
                startup.cameraTourOut = result["camera-tour-out"].as<std::string>();
            }
            startup.quitAfterCameraTour = result.count("quit-after-camera-tour") != 0u;
            if (result.count("screenshot-frame") != 0u) {
                const std::string value  = result["screenshot-frame"].as<std::string>();
                uint32_t          frame  = 0;
                const auto        parsed = std::from_chars(value.data(), value.data() + value.size(), frame);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || frame == 0u || frame > 1000000u) {
                    startup.valid = false;
                    startup.error = "Invalid --screenshot-frame option: require integer in [1,1000000]";
                } else {
                    startup.screenshotFrame = frame;
                }
            }
            startup.play = std::any_of(args.args.begin(), args.args.end(), [](const char *arg) { return std::string_view(arg) == "--play"; });
            startup.quitAfterScreenshot = result.count("quit-after-screenshot") != 0u;
            const auto readCount        = [&](const char *name, uint32_t minimum, uint32_t &output) {
                if (result.count(name) == 0u)
                    return true;
                const std::string value     = result[name].as<std::string>();
                uint32_t          candidate = 0;
                const auto        parsed    = std::from_chars(value.data(), value.data() + value.size(), candidate);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || candidate < minimum || candidate > 10000u)
                    return false;
                output = candidate;
                return true;
            };
            if (startup.valid &&
                (!readCount("gpu-profile-frames", 1u, startup.gpuProfileFrames) ||
                 !readCount("gpu-profile-warmup", 0u, startup.gpuProfileWarmup))) {
                startup.valid = false;
                startup.error = "Invalid GPU profile options: require frames in [1,10000] and optional warmup in [0,10000]";
            }
            startup.gpuProfileValidation = result.count("gpu-profile-validation") != 0u;
            startup.quitAfterGpuProfile  = result.count("quit-after-gpu-profile") != 0u;
            if (startup.valid &&
                (startup.quitAfterGpuProfile || startup.gpuProfileValidation || result.count("gpu-profile-warmup") != 0u) &&
                !startup.gpuProfileFrames) {
                startup.valid = false;
                startup.error = "Invalid GPU profile options: require --gpu-profile-frames in [1,10000]";
            }
            for (size_t i = 1; i < args.args.size() && startup.valid; ++i) {
                if (!args.args[i])
                    continue;
                const std::string_view arg(args.args[i]);
                if (arg == "--aurora-prepare-workers" || arg == "--aurora-encode-workers") {
                    if (i + 1 >= args.args.size() || !args.args[i + 1]) {
                        startup.valid = false;
                        startup.error = "Invalid " + std::string(arg) + " option: missing value";
                        break;
                    }
                    const std::string_view val(args.args[++i]);
                    uint32_t               count  = 0;
                    const auto             parsed = std::from_chars(val.data(), val.data() + val.size(), count);
                    if (parsed.ec != std::errc{} || parsed.ptr != val.data() + val.size() || !count || count > 64u) {
                        startup.valid = false;
                        startup.error = "Invalid " + std::string(arg) + " option: require integer in [1,64]";
                        break;
                    }
                    if (arg == "--aurora-prepare-workers")
                        startup.prepareWorkers = count;
                    else
                        startup.encodeWorkers = count;
                } else if (arg == "--aurora-transient-aliasing") {
                    if (i + 1 >= args.args.size() || !args.args[i + 1]) {
                        startup.valid = false;
                        startup.error = "Invalid --aurora-transient-aliasing option: missing value";
                        break;
                    }
                    const std::string_view mode(args.args[++i]);
                    if (mode == "object")
                        startup.aliasingMode = aurora::TransientAliasingMode::OBJECT;
                    else if (mode == "heap")
                        startup.aliasingMode = aurora::TransientAliasingMode::HEAP;
                    else {
                        startup.valid = false;
                        startup.error = "Invalid --aurora-transient-aliasing option: expected 'object' or 'heap'";
                    }
                } else if (arg == "--aurora-resource-descriptors" || arg == "--aurora-sampler-descriptors" || arg == "--aurora-descriptor-sets") {
                    if (i + 1 >= args.args.size() || !args.args[i + 1]) {
                        startup.valid = false;
                        startup.error = "Invalid " + std::string(arg) + " option: missing value";
                        break;
                    }
                    const std::string_view val(args.args[++i]);
                    uint32_t               count  = 0;
                    const auto             parsed = std::from_chars(val.data(), val.data() + val.size(), count);
                    if (parsed.ec != std::errc{} || parsed.ptr != val.data() + val.size() || !count ||
                        count > aurora::RendererInitInfo::MAX_DESCRIPTOR_COUNT) {
                        startup.valid = false;
                        startup.error = "Invalid " + std::string(arg) + " option: require integer in [1," +
                                        std::to_string(aurora::RendererInitInfo::MAX_DESCRIPTOR_COUNT) + "]";
                        break;
                    }
                    if (arg == "--aurora-resource-descriptors")
                        startup.resourceDescriptors = count;
                    else if (arg == "--aurora-sampler-descriptors")
                        startup.samplerDescriptors = count;
                    else
                        startup.descriptorSets = count;
                }
            }
            return startup;
        }

        // World paths are project-relative: either from the project dir or its assets dir.
        std::string ResolveWorldPath(const sky::ProjectDescriptor &project, const std::string &path)
        {
            const std::filesystem::path worldPath(path);
            if (worldPath.is_absolute()) {
                return worldPath.string();
            }
            std::error_code             ec;
            const std::filesystem::path fromProject = std::filesystem::path(project.Dir()) / worldPath;
            if (std::filesystem::exists(fromProject, ec)) {
                return fromProject.string();
            }
            return (std::filesystem::path(project.AssetsDir()) / worldPath).string();
        }

        bool StageProjectShaderBundle(const ProjectDescriptor &project, FileSystemPtr &bundle, std::string &error);

        class HubTarget : public IUiTarget {
        public:
            explicit HubTarget(ProjectManagerView *view) : view(view)
            {
            }
            void OnPointer(const sky::ui::UIPointerEvent &event) override
            {
                if (view != nullptr) {
                    view->OnPointerEvent(event);
                }
            }
            bool WantsInput() const override
            {
                return view != nullptr;
            }

        private:
            ProjectManagerView *view = nullptr;
        };

        class ShellTarget : public IUiTarget {
        public:
            explicit ShellTarget(EditorShell *shell) : shell(shell)
            {
            }
            void OnPointer(const sky::ui::UIPointerEvent &event) override
            {
                if (shell != nullptr) {
                    shell->DispatchPointer(event);
                }
            }
            void OnKey(const sky::ui::UIKeyEvent &event) override
            {
                if (shell != nullptr) {
                    shell->DispatchKey(event);
                }
            }
            void OnText(const sky::ui::UITextInputEvent &event) override
            {
                if (shell != nullptr) {
                    shell->DispatchText(event);
                }
            }
            bool WantsInput() const override
            {
                return shell != nullptr && shell->WantsInput();
            }

        private:
            EditorShell *shell = nullptr;
        };
    } // namespace

    std::unique_ptr<IUiTarget> MakeHubTarget(ProjectManagerView *view)
    {
        return std::make_unique<HubTarget>(view);
    }

    std::unique_ptr<IUiTarget> MakeShellTarget(EditorShell *shell)
    {
        return std::make_unique<ShellTarget>(shell);
    }

    SandboxModule::SandboxModule() = default;
    SandboxModule::~SandboxModule()
    {
        EditorCore::GetCommandService().SetHistoryDispatcher({});
        EditorCore::GetCommandService().SetExecutionDispatcher({});
        CancelSceneActions();
        for (const auto &id : opinionActions)
            EditorActionRegistry::Get()->Remove("global", id);
        opinionActions.clear();
        BindWorldEditor(nullptr);
        renderer.SetInputLostCallback({});
        CancelProjectCreation();
    }

    void SandboxModule::RegisterMeta()
    {
        RegisterEditorSettings(SerializationContext::Get());
        ViewportControlSettings::Reflect();
        SceneStructureSettings::Reflect();
        refldemo::RegisterTypes(SerializationContext::Get());
    }

    bool SandboxModule::Init(const sky::StartArguments &args)
    {
        const StartupOptions startup = ParseStartupOptions(args);
        if (!startup.valid) {
            LOG_E(TAG, "%s", startup.error.empty() ? "Invalid startup options" : startup.error.c_str());
            return false;
        }
        const auto api                = ParseApiArgs(args);
        rhiName                       = ApiName(api);
        const std::string projectPath = ParseProjectArg(args);
        hubMode                       = projectPath.empty();

        // Editor mode: read the project and take the single-instance lock BEFORE
        // any window/GPU work, so a second editor on the same project refuses
        // cheaply (ModuleManager ignores a failed Init, so also request exit).
        if (!hubMode) {
            project.Read(projectPath);
            if (!projectLock.Acquire(project.Dir())) {
                LOG_E(TAG, "project already open in another editor: %s", project.Dir().c_str());
                if (auto *system = Interface<ISystemNotify>::Get()->GetApi()) {
                    system->SetExit();
                }
                return false;
            }
        }

        // The separate preview window is not created: the design makes the
        // preview a docked panel by default (floating/tear-out is reserved), and
        // docking is not implemented yet, so no standalone window is opened.
        const bool renderPass =
            std::any_of(args.args.begin(), args.args.end(), [](const char *arg) { return std::string_view(arg) == "--aurora-vulkan-render-pass"; });
        sky::aurora::VulkanConfig vulkanConfig;
        vulkanConfig.dynamicRendering = !renderPass;
        FileSystemPtr shaderBundle;
        if (!hubMode && !project.resourceModules.empty()) {
            std::string error;
            if (!StageProjectShaderBundle(project, shaderBundle, error))
                LOG_E(TAG, "Project shaders unavailable; using editor shader resources: %s", error.c_str());
        }
        if (startup.gpuProfileFrames &&
            (hubMode || !renderer.ConfigureGpuProfiling(startup.gpuProfileWarmup, startup.gpuProfileFrames, startup.gpuProfileValidation))) {
            LOG_E(TAG, "GPU profiling requires a project and must be configured before renderer initialization");
            return false;
        }
        aurora::ShaderCacheHostConfig shaderCacheConfig;
        aurora::ParseShaderCacheHostArgs(args, shaderCacheConfig);
        renderer.ConfigureShaderCache(std::move(shaderCacheConfig));
        renderer.ConfigureExecution(startup.prepareWorkers, startup.encodeWorkers, startup.aliasingMode);
        renderer.ConfigureDescriptorBudgets(startup.resourceDescriptors, startup.samplerDescriptors, startup.descriptorSets);
        quitAfterGpuProfile = startup.quitAfterGpuProfile;
        if (!renderer.Init("SandboxEditor", 1280, 720, api, false, vulkanConfig, std::move(shaderBundle))) {
            return false;
        }
        initialized = true;

        // The UI uses physical pixels, so the theme follows the window's device scale.
        systemUiScale = 1.0f;
        if (const auto *window = sky::NativeWindowManager::Get()->GetMainWindow()) {
            systemUiScale = window->GetDpiScale();
        }
        if (const char *env = std::getenv("SKY_UI_SCALE")) {
            const float value = static_cast<float>(std::atof(env));
            if (value >= 0.5f && value <= 4.0f) {
                systemUiScale = value;
            }
        }
        uiScale = EffectiveUiScale();

        // No project -> hub (Project Manager); otherwise the editor shell.
        skipUserLayout = !startup.cameraTour.empty();
        bool ok        = false;
        if (hubMode) {
            ok = BuildHub();
        } else {
            std::string error;
            ok = BuildEditor(error);
            if (ok) {
                ProjectRegistry::Get()->Add(projectPath);
            } else {
                LOG_E(TAG, "%s", error.c_str());
            }
        }
        if (!ok) {
            return false;
        }

        // Startup automation: `--world <path>` opens a world without the dialog and
        // `--play` enters PIE (a missing world falls back to the project's default scene).
        // Deferred to the first Tick: component types are registered by later modules.
        if (!hubMode) {
            if (!startup.world.empty()) {
                startupWorld = ResolveWorldPath(project, startup.world);
            } else if (startup.play && !project.defaultScene.empty()) {
                startupWorld = ResolveWorldPath(project, project.defaultScene);
            }
            startupPending        = !startupWorld.empty();
            autoPlayPending       = startup.play;
            startupAsset          = startup.asset;
            screenshotPath        = startup.screenshot;
            screenshotFrame       = startup.screenshotFrame;
            quitAfterScreenshot   = startup.quitAfterScreenshot;
            completedRenderFrames = 0;
            screenshotRequested   = false;
            screenshotTimedOut    = false;
            screenshotStarted     = std::chrono::steady_clock::now();
            if (!startup.cameraTour.empty()) {
                cameraTour              = CameraTourState{};
                cameraTour.outDir       = startup.cameraTourOut;
                cameraTour.quitWhenDone = startup.quitAfterCameraTour;
                if (!LoadCameraTour(startup.cameraTour)) {
                    LOG_E(TAG, "Failed to load camera tour '%s'", startup.cameraTour.c_str());
                    return false;
                }
            }
        }
        renderer.SetReadbackCallback([this](const sky::aurora::ViewportReadback &pixels) { SaveScreenshot(pixels); });
        renderer.SetRendererEventObserver([this](const sky::aurora::RendererEvent &event) {
            const auto *completed = std::get_if<sky::aurora::FrameCompleted>(&event);
            if (!completed || completed->submissionSerial == 0)
                return;
            ++completedRenderFrames;

            const auto now = std::chrono::steady_clock::now();
            FrameProfilerSample sample;
            sample.sequence = completed->sequence;
            if (hasFrameCompletedTime) {
                sample.frameIntervalMs = std::chrono::duration<double, std::milli>(now - lastFrameCompletedTime).count();
            }
            lastFrameCompletedTime = now;
            hasFrameCompletedTime  = true;

            const auto &t                  = completed->telemetry;
            sample.totalPasses             = t.totalPasses;
            sample.livePasses              = t.livePasses;
            sample.culledPasses            = t.culledPasses;
            sample.rasterPasses            = t.rasterPasses;
            sample.computePasses           = t.computePasses;
            sample.copyPasses              = t.copyPasses;
            sample.customPasses            = t.customPasses;
            sample.drawCalls               = t.drawCalls;
            sample.computeDispatches       = t.computeDispatches;
            sample.barriers                = t.barriers;
            sample.prepareWorkers          = t.prepareWorkers;
            sample.encodeWorkers           = t.encodeWorkers;
            sample.prepareChunks           = t.prepareChunks;
            sample.prepareSerialFallback   = t.prepareSerialFallback;
            sample.encodeTasks             = t.encodeTasks;
            sample.encodeBatches           = t.encodeBatches;
            sample.encodeSerialFallback    = t.encodeSerialFallback;
            sample.applyMs                 = t.applyMs;
            sample.prepareMs               = t.prepareMs;
            sample.buildGraphMs            = t.buildGraphMs;
            sample.compileMs               = t.compileMs;
            sample.encodeWaitMs            = t.encodeWaitMs;
            sample.submitMs                = t.submitMs;
            sample.totalCpuMs              = t.totalCpuMs;
            sample.aliasingMode            = t.aliasingMode == sky::aurora::TransientAliasingMode::HEAP ? FrameAliasingMode::HEAP
                                                                                                        : FrameAliasingMode::OBJECT;
            sample.transientLogicalBytes   = t.transientLogicalBytes;
            sample.transientPhysicalBytes  = t.transientPhysicalBytes;
            sample.transientHeapBlocks     = t.transientHeapBlocks;
            sample.transientObjectAliases  = t.transientObjectAliases;
            sample.transientHeapAliases    = t.transientHeapAliases;
            sample.transientEvictions      = t.transientEvictions;
            sample.uploadPages             = t.uploadPages;
            sample.uploadCopyPasses        = t.uploadCopyPasses;
            sample.uploadBytes             = t.uploadBytes;
            sample.psoHits                 = t.psoHits;
            sample.psoMisses               = t.psoMisses;
            sample.renderPassHits          = t.renderPassHits;
            sample.renderPassMisses        = t.renderPassMisses;
            sample.framebufferHits         = t.framebufferHits;
            sample.framebufferMisses       = t.framebufferMisses;
            sample.framebufferEntries      = t.framebufferEntries;
            sample.resourceDescriptorsUsed = t.resourceDescriptorsUsed;
            sample.samplerDescriptorsUsed  = t.samplerDescriptorsUsed;
            sample.descriptorSetsUsed      = t.descriptorSetsUsed;

            if (const auto *profile = std::get_if<sky::aurora::FrameGpuProfile>(&completed->gpuProfile)) {
                sample.gpuProfileAvailable = true;
                sample.gpuTotalMs          = profile->totalMilliseconds;
                sample.gpuPasses.reserve(profile->intervals.size());
                for (const auto &interval : profile->intervals) {
                    sample.gpuPasses.push_back({interval.label, interval.milliseconds});
                }
            }
            profilerModel.PushSample(sample);
            lastProfilerSample    = sample;
            hasLastProfilerSample = true;
            shell.SetFrameStats(profilerModel.SmoothedFps());
        });

        renderer.SetGuiSource(
            [this](uint32_t surfaceId, sky::ui::UIPaintContext &context, uint32_t w, uint32_t h) { PaintGui(surfaceId, context, w, h); });

        mouseBinder.Bind(this);
        keyBinder.Bind(this);
        return true;
    }

    bool SandboxModule::BuildHub()
    {
        ProjectRegistry::Get()->Load();
        if (!RegisterPreferencePages()) {
            return false;
        }
        LoadPreferences();

        // The hub has no EditorShell, so apply the DPI/UI scale to the default
        // theme directly (the hub built its views at 1.0 before).
        SetDefaultUiTheme(MakeDarkTheme(EffectiveUiScale()));

        hubContext = std::make_unique<sky::ui::UIContext>();
        auto view  = std::make_unique<ProjectManagerView>();
        hubView    = view.get();
        hubTarget  = MakeHubTarget(hubView);
        hubView->SetTextSystem(renderer.GetTextSystem());
        // Fill the whole window (default layout is a zero-size point anchor).
        sky::ui::UILayoutParams fill;
        fill.anchorMinX = 0.0f;
        fill.anchorMaxX = 1.0f;
        fill.anchorMinY = 0.0f;
        fill.anchorMaxY = 1.0f;
        view->SetLayout(fill);
        hubView->onOpen   = [this](const std::string &path) { OpenProject(path); };
        hubView->onAdd    = [this]() { AddProject(); };
        hubView->onNew    = [this]() { NewProject(); };
        hubView->onRemove = [this](const std::string &path) { RemoveFromList(path); };
        hubView->onDelete = [this](const std::string &path) { DeleteProjectFolder(path); };
        hubView->onQuit   = [this]() {
            if (auto *system = Interface<ISystemNotify>::Get()->GetApi()) {
                system->SetExit();
            }
        };
        hubView->SetEngineVersion(sky::kEngineVersion);
        hubContext->AddChild(std::move(view));

        auto dialog = std::make_unique<FileBrowserDialog>(renderer.GetTextSystem());
        browser     = dialog.get();
        dialog->SetLayout(fill);
        dialog->SetOnResult([this](const FileBrowserResult &result) { OnFileBrowserResult(result); });
        hubContext->AddChild(std::move(dialog));

        RefreshHubRecent();
        if (auto *window = sky::NativeWindowManager::Get()->GetMainWindow()) {
            window->SetTitle("Project Manager - SkyEngine Editor");
        }
        LOG_I(TAG, "project manager (hub) mode");
        return true;
    }

    float SandboxModule::EffectiveUiScale() const
    {
        return ComputeEditorUiScale(systemUiScale, editorSettings.uiScale);
    }

    void SandboxModule::SaveScreenshot(const sky::aurora::ViewportReadback &pixels)
    {
        LOG_I(TAG, "scene readback received: %ux%u (%zu bytes, path '%s')", pixels.extent.width, pixels.extent.height, pixels.bytes.size(),
              screenshotPath.c_str());
        if (!pendingHostCaptures.empty()) {
            auto pending = std::move(pendingHostCaptures);
            pendingHostCaptures.clear();
            const bool validRgba = pixels.format == sky::aurora::PixelFormat::RGBA8_UNORM &&
                                   pixels.extent.width > 0u && pixels.extent.height > 0u;
            for (auto &req : pending) {
                if (!req.done) {
                    continue;
                }
                if (!validRgba) {
                    req.done(false, "scene readback produced unsupported or empty pixels", 0, 0);
                    continue;
                }
                std::string encoded;
                uint32_t    outW = 0;
                uint32_t    outH = 0;
                if (EncodeScreenshotPngBase64(pixels.extent.width, pixels.extent.height, pixels.bytes, req.maxWidth, encoded, outW, outH)) {
                    req.done(true, std::move(encoded), outW, outH);
                } else {
                    req.done(false, "failed to encode RGBA8 readback as PNG", 0, 0);
                }
            }
        }
        if (cameraTour.waitingShot && !cameraTour.pendingShotPath.empty()) {
            const std::string targetPath = cameraTour.pendingShotPath;
            cameraTour.pendingShotPath.clear();
            cameraTour.waitingShot = false;
            if (pixels.format == sky::aurora::PixelFormat::RGBA8_UNORM && pixels.extent.width > 0u && pixels.extent.height > 0u &&
                WriteScreenshotPng(targetPath, pixels.extent.width, pixels.extent.height, pixels.bytes)) {
                LOG_I(TAG, "EDITOR_TOUR_SHOT path=%s width=%u height=%u", targetPath.c_str(), pixels.extent.width, pixels.extent.height);
            } else {
                LOG_E(TAG, "EDITOR_TOUR_SHOT_FAILED path=%s", targetPath.c_str());
            }
            std::fflush(stdout);
            if (cameraTour.finished && cameraTour.quitWhenDone) {
                if (auto *system = Interface<ISystemNotify>::Get()->GetApi()) {
                    system->SetExit();
                }
            }
            return;
        }
        if (screenshotPath.empty() || pixels.extent.width == 0u || pixels.extent.height == 0u) {
            return;
        }
        if (pixels.format == sky::aurora::PixelFormat::RGBA8_UNORM &&
            WriteScreenshotPng(screenshotPath, pixels.extent.width, pixels.extent.height, pixels.bytes)) {
            LOG_I(TAG, "screenshot written: %s (%ux%u)", screenshotPath.c_str(), pixels.extent.width, pixels.extent.height);
        } else {
            LOG_E(TAG, "failed to write RGBA8 screenshot: %s", screenshotPath.c_str());
        }
        screenshotPath.clear();
        if (quitAfterScreenshot) {
            if (auto *system = Interface<ISystemNotify>::Get()->GetApi())
                system->SetExit();
        }
    }

    bool SandboxModule::LoadCameraTour(const std::string &path)
    {
        std::filesystem::path tourPath(path);
        std::error_code       ec;
        if (!tourPath.is_absolute() && !project.Dir().empty()) {
            const auto fromProject = std::filesystem::path(project.Dir()) / tourPath;
            if (std::filesystem::exists(fromProject, ec)) {
                tourPath = fromProject;
            }
        }
        std::ifstream file(tourPath, std::ios::binary);
        if (!file.is_open()) {
            return false;
        }
        const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (text.empty()) {
            return false;
        }
        rapidjson::Document doc;
        doc.Parse(text.c_str(), text.size());
        if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("waypoints") || !doc["waypoints"].IsArray()) {
            return false;
        }
        if (doc.HasMember("warmupFrames") && doc["warmupFrames"].IsUint()) {
            cameraTour.warmupFrames = doc["warmupFrames"].GetUint();
        }
        const auto readVec3 = [](const rapidjson::Value &obj, const char *key, Vector3 &out) {
            if (!obj.HasMember(key) || !obj[key].IsArray() || obj[key].Size() != 3u) {
                return false;
            }
            const auto &arr = obj[key];
            if (!arr[0].IsNumber() || !arr[1].IsNumber() || !arr[2].IsNumber()) {
                return false;
            }
            out = Vector3(static_cast<float>(arr[0].GetDouble()), static_cast<float>(arr[1].GetDouble()), static_cast<float>(arr[2].GetDouble()));
            return true;
        };
        cameraTour.waypoints.clear();
        for (const auto &wpVal : doc["waypoints"].GetArray()) {
            if (!wpVal.IsObject()) {
                return false;
            }
            CameraTourWaypoint wp;
            if (wpVal.HasMember("name") && wpVal["name"].IsString()) {
                wp.name = wpVal["name"].GetString();
            }
            if (!readVec3(wpVal, "position", wp.position) || !readVec3(wpVal, "target", wp.target)) {
                return false;
            }
            if (wpVal.HasMember("frames") && wpVal["frames"].IsUint() && wpVal["frames"].GetUint() > 0u) {
                wp.frames = wpVal["frames"].GetUint();
            }
            if (wpVal.HasMember("screenshot") && wpVal["screenshot"].IsString()) {
                wp.screenshot = wpVal["screenshot"].GetString();
            }
            cameraTour.waypoints.push_back(std::move(wp));
        }
        if (cameraTour.waypoints.empty()) {
            return false;
        }
        if (!cameraTour.outDir.empty()) {
            std::filesystem::create_directories(cameraTour.outDir, ec);
        }
        cameraTour.active = true;
        LOG_I(TAG, "loaded camera tour '%s' (%zu waypoints, warmup=%u)", tourPath.string().c_str(), cameraTour.waypoints.size(),
              cameraTour.warmupFrames);
        return true;
    }

    void SandboxModule::UpdateCameraTour(sky::World *displayWorld)
    {
        if (!cameraTour.active || cameraTour.finished || !viewportController || !displayWorld) {
            return;
        }
        const auto &waypoints = cameraTour.waypoints;
        if (waypoints.empty()) {
            cameraTour.finished = true;
            return;
        }
        if (cameraTour.waitingShot) {
            return;
        }
        const bool newRenderedFrame = completedRenderFrames > cameraTour.lastRenderFrame;
        if (newRenderedFrame) {
            cameraTour.lastRenderFrame = completedRenderFrames;
        }

        // Compute target camera pose for the current warmup or waypoint segment.
        Vector3 pos = waypoints[0].position;
        Vector3 tgt = waypoints[0].target;
        if (!cameraTour.inWarmup) {
            const auto &curr = waypoints[cameraTour.waypointIdx];
            const auto &prev = cameraTour.waypointIdx > 0u ? waypoints[cameraTour.waypointIdx - 1u] : curr;
            const float rawT = curr.frames > 0u ? std::clamp(static_cast<float>(cameraTour.phaseFrame) / static_cast<float>(curr.frames), 0.f, 1.f)
                                                : 1.f;
            const float s    = rawT * rawT * (3.f - 2.f * rawT);
            pos              = prev.position + (curr.position - prev.position) * s;
            tgt              = prev.target + (curr.target - prev.target) * s;
        }
        viewportController->camera.LookAt(pos, tgt);

        if (!newRenderedFrame) {
            return;
        }

        if (cameraTour.inWarmup) {
            ++cameraTour.phaseFrame;
            if (cameraTour.phaseFrame >= cameraTour.warmupFrames) {
                cameraTour.inWarmup    = false;
                cameraTour.phaseFrame  = 0;
                cameraTour.waypointIdx = 0;
            }
            return;
        }

        const auto &curr = waypoints[cameraTour.waypointIdx];
        WorldStreamingStats streamStats;
        if (const auto *streaming = displayWorld->FindStreaming()) {
            streamStats = streaming->GetStats();
        }
        const uint64_t bridgeEval = renderer.LastSceneBridgeEvaluatedActors();
        const uint32_t draws      = hasLastProfilerSample ? lastProfilerSample.drawCalls : 0u;
        const double   cpuMs      = hasLastProfilerSample ? lastProfilerSample.totalCpuMs : 0.0;
        const double   prepareMs  = hasLastProfilerSample ? lastProfilerSample.prepareMs : 0.0;
        const double   encodeMs   = hasLastProfilerSample ? lastProfilerSample.encodeWaitMs : 0.0;
        const double   gpuMs      = (hasLastProfilerSample && lastProfilerSample.gpuProfileAvailable) ? lastProfilerSample.gpuTotalMs : -1.0;
        const double   intervalMs = hasLastProfilerSample ? lastProfilerSample.frameIntervalMs : 0.0;

        LOG_I(TAG,
              "EDITOR_TOUR_FRAME wp=%s wp_idx=%zu frame=%u pos=(%.1f,%.1f,%.1f) activeCells=%zu readyCells=%zu prepCells=%zu failCells=%zu "
              "matCells=%zu totalCells=%zu worldActors=%zu bridgeEval=%llu draws=%u cpuMs=%.3f prepareMs=%.3f encodeMs=%.3f gpuMs=%.3f "
              "streamMs=%.3f renderTickMs=%.3f intervalMs=%.3f%s%s",
              curr.name.c_str(), cameraTour.waypointIdx, cameraTour.phaseFrame, pos.x, pos.y, pos.z, streamStats.activeCells,
              streamStats.readyCells, streamStats.preparingCells, streamStats.failedCells, streamStats.materializedCells, streamStats.totalCells,
              displayWorld->GetActors().size(), static_cast<unsigned long long>(bridgeEval), draws, cpuMs, prepareMs, encodeMs, gpuMs,
              cameraTour.lastStreamingMs, cameraTour.lastRendererTickMs, intervalMs,
              streamStats.firstError.empty() ? "" : " err=", streamStats.firstError.c_str());
        if (cameraTour.phaseFrame % 15u == 0u) {
            std::fflush(stdout);
        }

        ++cameraTour.phaseFrame;
        if (cameraTour.phaseFrame > curr.frames) {
            if (!curr.screenshot.empty() && !cameraTour.outDir.empty()) {
                cameraTour.pendingShotPath = (std::filesystem::path(cameraTour.outDir) / curr.screenshot).string();
                cameraTour.waitingShot     = true;
                renderer.RequestSceneReadback();
            }
            cameraTour.phaseFrame = 0;
            ++cameraTour.waypointIdx;
            if (cameraTour.waypointIdx >= waypoints.size()) {
                cameraTour.finished = true;
                LOG_I(TAG, "EDITOR_TOUR_COMPLETE waypoints=%zu completedFrames=%llu", waypoints.size(),
                      static_cast<unsigned long long>(completedRenderFrames));
                std::fflush(stdout);
                if (cameraTour.quitWhenDone && !cameraTour.waitingShot) {
                    if (auto *system = Interface<ISystemNotify>::Get()->GetApi()) {
                        system->SetExit();
                    }
                }
            }
        }
    }

    void SandboxModule::Quit()
    {
        QueueSceneAction(SceneActionKind::QUIT);
    }

    void SandboxModule::PerformQuit()
    {
        if (shell.IsAssetViewerOpen()) {
            quitAfterAssetClose = true;
            shell.RequestCloseAssetViews();
            return;
        }
        quitAfterAssetClose = false;
        if (viewportController)
            viewportController->Cancel();
        StopPlay();
        if (worldDocument != nullptr && worldDocument->IsDirty() && !worldDocument->Save()) {
            LOG_E(TAG, "Cannot quit before saving scene: %s", worldDocument->GetLastError().c_str());
            return;
        }
        if (auto *system = Interface<ISystemNotify>::Get()->GetApi()) {
            system->SetExit();
        }
    }

    bool SandboxModule::ValidateProject(const ProjectDescriptor &descriptor, std::string &message)
    {
        if (descriptor.engineVersion.empty() || descriptor.engineVersion == sky::kEngineVersion) {
            return true;
        }
        if (descriptor.engineVersion > std::string(sky::kEngineVersion)) {
            message = "Project requires engine " + descriptor.engineVersion + " (running " + sky::kEngineVersion + ")";
            return false;
        }
        message = "Project made with " + descriptor.engineVersion + "; running " + sky::kEngineVersion;
        return true;
    }

    void SandboxModule::OpenProject(const std::string &skyprojPath)
    {
        if (projectCreationThread.joinable()) {
            return;
        }
        if (!project.Read(skyprojPath)) {
            if (hubView != nullptr) {
                hubView->SetStatus("Failed to open: " + skyprojPath);
            }
            return;
        }
        std::string message;
        if (!ValidateProject(project, message)) {
            if (hubView != nullptr) {
                hubView->SetStatus(message);
            }
            return;
        }
        if (!projectLock.Acquire(project.Dir())) {
            if (hubView != nullptr) {
                hubView->SetStatus("Project is already open in another editor: " + project.name);
            }
            return;
        }
        if (!BuildEditor(message)) {
            projectLock.Release();
            if (hubView != nullptr) {
                hubView->SetStatus(message);
            }
            LOG_E(TAG, "%s", message.c_str());
            return;
        }
        ProjectRegistry::Get()->Add(skyprojPath);
        // Keep the hub and its error display alive until project initialization succeeds.
        hubView = nullptr;
        browser = nullptr;
        hubContext.reset();
        hubMode = false;
    }

    void SandboxModule::AddProject()
    {
        if (browser == nullptr || projectCreationThread.joinable()) {
            return;
        }
        FileBrowserRequest request;
        request.mode      = FileBrowserMode::OPEN_PROJECT;
        request.title     = "Add Existing Project";
        request.filters   = {{"SkyEngine Project (*.skyproj)", {"skyproj"}}};
        request.directory = DefaultProjectsDirectory();
        browser->Open(request);
        if (hubView != nullptr) {
            hubView->SetStatus("Choose a *.skyproj to add");
        }
    }

    void SandboxModule::OnFileBrowserResult(const FileBrowserResult &result)
    {
        if (!result.accepted || hubView == nullptr || projectCreationThread.joinable()) {
            return;
        }
        if (result.directory) {
            CreateProjectFromResult(result);
        } else {
            AddProjectFromResult(result);
        }
    }

    namespace {
        std::string FindPackagingScript()
        {
            std::error_code error;
            const char     *envRoot = std::getenv("SKY_ENGINE_ROOT");
            if (envRoot != nullptr) {
                const auto candidate = std::filesystem::path(envRoot) / "python" / "package_project.py";
                if (std::filesystem::is_regular_file(candidate, error)) {
                    return candidate.string();
                }
            }
            std::filesystem::path dir;
            if (Platform::Get() != nullptr) {
                dir = std::filesystem::path(Platform::Get()->GetBundlePath());
            }
            for (int i = 0; i < 6 && !dir.empty(); ++i) {
                const auto candidate = dir / "python" / "package_project.py";
                if (std::filesystem::is_regular_file(candidate, error)) {
                    return candidate.string();
                }
                dir = dir.parent_path();
            }
            return {};
        }

        const char *FindPythonCommand()
        {
            if (const char *env = std::getenv("SKY_PYTHON")) {
                return env;
            }
#if defined(_WIN32)
            return "python";
#else
            return "python3";
#endif
        }

        std::string Utf8Argument(const std::filesystem::path &path)
        {
            const auto utf8 = path.u8string();
            return {utf8.begin(), utf8.end()};
        }

        bool StageProjectShaderBundle(const ProjectDescriptor &project, FileSystemPtr &bundle, std::string &error)
        {
            const auto script = FindPackagingScript();
            if (script.empty()) {
                error = "Cannot locate python/package_project.py (set SKY_ENGINE_ROOT)";
                return false;
            }
            // The per-project staging root is protected by the editor's project lock.
            const auto  root = std::filesystem::path(project.Dir()) / "Intermediate" / "editor-shaders";
            ProcessDesc desc;
            desc.args    = {Utf8Argument(FindPythonCommand()),
                            "-X",
                            "utf8",
                            Utf8Argument(script),
                            "stage-shaders",
                            "--project",
                            Utf8Argument(project.filePath),
                            "--destination",
                            Utf8Argument(root / "assets" / "shaders")};
            auto process = CreateProcess();
            if (!process || !process->Start(desc)) {
                error = "Cannot start the shader staging tool (check SKY_PYTHON and PATH)";
                return false;
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            bool       outEof = false, errEof = false;
            int        exitCode = 0;
            while (!outEof || !errEof || !process->WaitFor(10, exitCode)) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    process->Kill();
                    process->WaitFor(1000, exitCode);
                    error = "Shader source staging timed out";
                    return false;
                }
                uint8_t bytes[4096];
                if (!outEof)
                    process->ReadStdout(bytes, sizeof(bytes), outEof);
                if (!errEof) {
                    const size_t count = process->ReadStderr(bytes, sizeof(bytes), errEof);
                    error.append(reinterpret_cast<const char *>(bytes), count);
                    if (error.size() > 8192)
                        error.erase(0, error.size() - 8192);
                }
            }
            if (exitCode != 0) {
                if (error.empty())
                    error = "Shader source staging exited with code " + std::to_string(exitCode);
                return false;
            }
            bundle = new NativeFileSystem(root);
            return true;
        }
    } // namespace

    void SandboxModule::CreateProjectFromResult(const FileBrowserResult &result)
    {
        if (hubView == nullptr || projectCreationThread.joinable()) {
            return;
        }
        const std::filesystem::path target(result.path);
        const std::string           name   = target.filename().string();
        const std::string           parent = target.parent_path().string();
        if (name.empty() || parent.empty()) {
            hubView->SetStatus("Invalid project location");
            return;
        }
        if (std::filesystem::exists(target)) {
            hubView->SetStatus("Target already exists: " + result.path);
            return;
        }

        // Creation is implemented by the packaging CLI (single implementation).
        const std::string script = FindPackagingScript();
        if (script.empty()) {
            hubView->SetStatus("Cannot locate python/package_project.py (set SKY_ENGINE_ROOT)");
            return;
        }
        // Process argv is UTF-8; the file browser's filesystem paths use the native encoding.
        sky::ProcessDesc desc;
        desc.args = {Utf8Argument(FindPythonCommand()),
                     "-u",
                     "-X",
                     "utf8",
                     Utf8Argument(script),
                     "create",
                     "--dir",
                     Utf8Argument(target.parent_path()),
                     "--name",
                     Utf8Argument(target.filename()),
                     "--progress"};
        StartProjectCreation(std::move(desc), (target / (name + ".skyproj")).string());
    }

    void SandboxModule::StartProjectCreation(sky::ProcessDesc desc, std::string path, std::chrono::milliseconds timeout)
    {
        if (projectCreationThread.joinable()) {
            return;
        }
        projectCreationState   = std::make_shared<ProjectCreationState>();
        projectCreationStarted = std::chrono::steady_clock::now();
        hubView->SetBusy(true);
        hubView->SetStatus("Creating project: starting Python (0s)");
        // The worker owns the process; UI and registry changes stay on the main thread.
        projectCreationThread =
            std::thread([desc = std::move(desc), path = std::move(path), state = projectCreationState, timeout]() {
                ProjectCreationResult result{path, {}, {}};
                auto                  process = sky::CreateProcess();
                if (state->cancel.load()) {
                    result.error = "Project creation cancelled";
                } else if (!process || !process->Start(desc)) {
                    result.error = "Cannot start Python (check SKY_PYTHON and PATH)";
                } else {
                    const auto  deadline = std::chrono::steady_clock::now() + timeout;
                    std::string pendingLine;
                    bool        stdoutEof  = false;
                    bool        stderrEof  = false;
                    const auto  readOutput = [&](bool stderrStream) {
                        uint8_t buffer[4096];
                        bool   &eof = stderrStream ? stderrEof : stdoutEof;
                        if (eof) {
                            return;
                        }
                        const size_t size =
                            stderrStream ? process->ReadStderr(buffer, sizeof(buffer), eof) : process->ReadStdout(buffer, sizeof(buffer), eof);
                        const std::string chunk(reinterpret_cast<const char *>(buffer), size);
                        result.output += chunk;
                        if (result.output.size() > 8192) {
                            result.output.erase(0, result.output.size() - 8192);
                        }
                        if (!stderrStream) {
                            pendingLine += chunk;
                            size_t end;
                            while ((end = pendingLine.find('\n')) != std::string::npos) {
                                const auto  line     = pendingLine.substr(0, end);
                                const char *stages[] = {"templates", "launchers", "directories", "descriptor"};
                                for (unsigned i = 0; i < 4; ++i) {
                                    if (line == std::string("[sky-create] ") + stages[i] || line == std::string("[sky-create] ") + stages[i] + "\r") {
                                        state->stage.store(i + 1);
                                    }
                                }
                                pendingLine.erase(0, end + 1);
                            }
                            if (pendingLine.size() > 8192) {
                                pendingLine.clear();
                            }
                        }
                    };
                    int exitCode = -1;
                    for (;;) {
                        if (state->cancel.load() || std::chrono::steady_clock::now() >= deadline) {
                            result.error = state->cancel.load() ? "Project creation cancelled" : "Project creation timed out";
                            process->Kill();
                            process->WaitFor(1000, exitCode);
                            break;
                        }
                        // Drain both pipes to avoid a child blocked on a full stdout/stderr buffer.
                        readOutput(false);
                        readOutput(true);
                        if (process->WaitFor(10, exitCode)) {
                            if (exitCode != 0) {
                                result.error = "Project creation failed (exit " + std::to_string(exitCode) + ")";
                            }
                            break;
                        }
                    }
                    const auto drainDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
                    while ((!stdoutEof || !stderrEof) && std::chrono::steady_clock::now() < drainDeadline) {
                        readOutput(false);
                        readOutput(true);
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(state->resultMutex);
                    state->result = std::move(result);
                }
                state->finished.store(true, std::memory_order_release);
            });
    }

    void SandboxModule::PollProjectCreation()
    {
        if (!projectCreationThread.joinable() || !projectCreationState) {
            return;
        }
        if (!projectCreationState->finished.load(std::memory_order_acquire)) {
            const char *stages[] = {"starting Python", "copying game template", "creating platform launchers", "creating asset directories",
                                    "writing project descriptor"};
            const auto  seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - projectCreationStarted).count();
            hubView->SetStatus(std::string("Creating project: ") + stages[projectCreationState->stage.load()] + " (" + std::to_string(seconds) +
                               "s)");
            return;
        }
        projectCreationThread.join();
        ProjectCreationResult result;
        {
            std::lock_guard<std::mutex> lock(projectCreationState->resultMutex);
            result = std::move(projectCreationState->result);
        }
        projectCreationState.reset();
        hubView->SetBusy(false);
        if (!result.output.empty()) {
            const auto tail = result.output.substr(result.output.size() > 768 ? result.output.size() - 768 : 0);
            LOG_I(TAG, "project creation output (tail): %s", tail.c_str());
        }
        ProjectDescriptor descriptor;
        if (result.error.empty() && (!descriptor.Read(result.path) || descriptor.name.empty())) {
            result.error = "Creation finished but project descriptor is missing or invalid: " + result.path;
        }
        std::string message;
        if (result.error.empty() && !ValidateProject(descriptor, message)) {
            result.error = message;
        }
        if (!result.error.empty()) {
            LOG_E(TAG, "%s", result.error.c_str());
            auto detail = result.output.substr(result.output.size() > 240 ? result.output.size() - 240 : 0);
            std::replace(detail.begin(), detail.end(), '\n', ' ');
            std::replace(detail.begin(), detail.end(), '\r', ' ');
            hubView->SetStatus(result.error + (detail.empty() ? "" : ": " + detail));
            return;
        }
        ProjectRegistry::Get()->Add(result.path);
        RefreshHubRecent();
        hubView->SetStatus("Created " + descriptor.name + " - select it and click Open");
        LOG_I(TAG, "created project '%s'", result.path.c_str());
    }

    void SandboxModule::CancelProjectCreation()
    {
        if (projectCreationThread.joinable()) {
            if (projectCreationState) {
                projectCreationState->cancel.store(true);
            }
            projectCreationThread.join();
        }
        projectCreationState.reset();
    }

    void SandboxModule::AddProjectFromResult(const FileBrowserResult &result)
    {
        ProjectDescriptor descriptor;
        if (!descriptor.Read(result.path)) {
            hubView->SetStatus("Not a valid project: " + result.path);
            return;
        }
        std::string message;
        if (!ValidateProject(descriptor, message)) {
            hubView->SetStatus(message);
            return;
        }
        ProjectRegistry::Get()->Add(result.path);
        RefreshHubRecent();
        hubView->SetStatus(message.empty() ? ("Added " + descriptor.name) : message);
    }

    void SandboxModule::RemoveFromList(const std::string &skyprojPath)
    {
        ProjectRegistry::Get()->Remove(skyprojPath);
        RefreshHubRecent();
        if (hubView != nullptr) {
            hubView->SetStatus("Removed from list");
        }
    }

    void SandboxModule::DeleteProjectFolder(const std::string &skyprojPath)
    {
        ProjectDescriptor descriptor;
        const std::string dir = descriptor.Read(skyprojPath) ? descriptor.Dir() : std::filesystem::path(skyprojPath).parent_path().string();
        std::error_code   error;
        std::filesystem::remove_all(dir, error);
        ProjectRegistry::Get()->Remove(skyprojPath);
        RefreshHubRecent();
        if (hubView != nullptr) {
            hubView->SetStatus(error ? ("Failed to delete: " + dir) : ("Deleted " + dir));
        }
    }

    void SandboxModule::NewProject()
    {
        if (browser == nullptr || projectCreationThread.joinable()) {
            return;
        }
        const std::string projectsDir = DefaultProjectsDirectory();
        std::error_code   error;
        std::filesystem::create_directories(projectsDir, error);

        FileBrowserRequest request;
        request.mode        = FileBrowserMode::SELECT_DIRECTORY;
        request.title       = "New Project - Choose Directory";
        request.directory   = projectsDir;
        request.defaultName = "MyProject";
        browser->Open(request);
        if (hubView != nullptr) {
            hubView->SetStatus("Choose a directory and project name");
        }
    }

    void SandboxModule::RefreshHubRecent()
    {
        if (hubView != nullptr) {
            hubView->SetRecent(ProjectRegistry::Get()->Recent());
        }
    }

    void SandboxModule::PaintGui(uint32_t surfaceId, sky::ui::UIPaintContext &context, uint32_t width, uint32_t height)
    {
        if (hubMode && hubContext != nullptr) {
            hubContext->SetContentSize(static_cast<float>(width), static_cast<float>(height));
            hubContext->Layout();
            hubContext->Paint(context);
            return;
        }
        shell.PaintSurface(surfaceId, context, static_cast<float>(width), static_cast<float>(height));
    }

    void SandboxModule::Start()
    {
        if (initialized) {
            // Command-line projects open during Init, before later modules register their builders.
            if (!hubMode) {
                if (const auto error = AssetDataBase::Get()->RebuildCacheFromScan(); !error.Succeeded())
                    LOG_E(TAG, "Cannot refresh project assets after module registration: %s", error.errors.front().code.message().c_str());
                else
                    EditorAssetCatalog::Get()->Refresh();
            }
            renderer.Start();
        }
    }

    void SandboxModule::Tick(float delta)
    {
        if (!initialized) {
            return;
        }
        ++tickCount;
        if (quitAfterGpuProfile && (renderer.IsGpuProfileComplete() || renderer.IsGpuProfileFailed())) {
            if (auto *system = Interface<ISystemNotify>::Get()->GetApi())
                system->SetExit();
        }
        if (!screenshotPath.empty() && !screenshotRequested && completedRenderFrames >= screenshotFrame) {
            renderer.RequestSceneReadback();
            screenshotRequested = true;
            LOG_I(TAG, "scene readback requested after %llu completed frames", static_cast<unsigned long long>(completedRenderFrames));
        }
        if (!screenshotPath.empty() && !screenshotTimedOut && std::chrono::steady_clock::now() - screenshotStarted > std::chrono::seconds(60)) {
            screenshotTimedOut = true;
            LOG_E(TAG, "scene capture timed out after 60 seconds (%llu completed frames, readback requested: %d)",
                  static_cast<unsigned long long>(completedRenderFrames), screenshotRequested ? 1 : 0);
            if (quitAfterScreenshot) {
                if (auto *system = Interface<ISystemNotify>::Get()->GetApi())
                    system->SetExit();
            }
        }
        PollProjectCreation();
        // Accept a released gesture before queued Save/Play observes this Tick's scene state.
        if (!hubMode && viewportController) {
            viewportController->SetEditing(playSession.GetState() == PlayState::Editing);
            if (!shell.IsPanelInputActive("viewport") && !viewportController->HasPendingRelease())
                viewportController->Cancel();
            if (!viewportController->HasPendingRelease())
                viewportController->Tick(delta);
        }
        DrainSceneActions();
        if (!hubMode) {
            // Run deferred cook requests (main thread) before rendering, then coalesce any build
            // completions into a single catalog rescan this frame.
            AssetCookService::Get()->Drain();
            EditorAssetCatalog::Get()->FlushRefresh();

            logService.Pump();

            // Tear-out: a tab dragged out of the dock area floats into its own
            // window (created here, then bound to the shell's per-window context).
            std::string floatPanel;
            if (shell.ConsumeFloatRequest(floatPanel)) {
                const uint32_t surfaceId = renderer.CreateSurface(floatPanel, 200, 200, 720, 480);
                if (surfaceId != 0) {
                    shell.SetSurfaceScale(surfaceId, renderer.SurfaceDpiScale(surfaceId));
                    shell.FloatPanelToSurface(floatPanel, surfaceId, FloatingPanel{});
                }
            }
        }
        if (!hubMode) {
            if (startupPending) {
                startupPending = false;
                OpenWorldPath(startupWorld);
                startupWorld.clear();
                if (autoPlayPending && worldDocument != nullptr) {
                    viewportController->Cancel();
                    if (playSession.Play()) {
                        shell.SetPlayState(playSession.GetState());
                        LOG_I(TAG, "PIE play");
                    } else {
                        LOG_E(TAG, "Cannot start Play: %s", worldDocument->GetLastError().c_str());
                    }
                }
                autoPlayPending = false;
            }
            if (!startupAsset.empty()) {
                const Uuid id = Uuid::CreateFromString(startupAsset);
                if (!id) {
                    LOG_W(TAG, "invalid startup asset id '%s'", startupAsset.c_str());
                    startupAsset.clear();
                } else {
                    std::string type;
                    if (EditorAssetCatalog::Get()->GetType(id, type)) {
                        LOG_I(TAG, "opening startup asset %s (%s)", startupAsset.c_str(), type.c_str());
                        OpenAssetById(id);
                        startupAsset.clear();
                    } else if (tickCount > 600u) {
                        LOG_W(TAG, "startup asset %s is not in the catalog", startupAsset.c_str());
                        startupAsset.clear();
                    }
                }
            }
            BindWorldEditor(worldDocument.get());
            if (playSession.GetState() == PlayState::Editing)
                RefreshActorCreationActions();
            worldEditor->Tick();
            RefreshOpinionActions();
            shell.TickAssetViews(delta);
            shell.TickTooltips(delta);
            if (quitAfterAssetClose) {
                if (!shell.IsAssetViewerOpen())
                    Quit();
                else if (!shell.AreAssetViewsClosing())
                    quitAfterAssetClose = false;
            }
            // Play-In-Editor: advances the runtime world only while playing; the
            // edit world is never ticked.
            EditorPlayStepDone completedStepDone;
            bool               completedStepOk = true;
            std::string        completedStepErr;
            if (pendingHostPlayStep.has_value()) {
                if (playSession.GetState() == PlayState::Editing) {
                    completedStepDone = std::move(pendingHostPlayStep->done);
                    completedStepOk   = false;
                    completedStepErr  = "PIE stopped before step completed";
                    pendingHostPlayStep.reset();
                } else if (pendingHostPlayStep->warmupFrames > 0u) {
                    --pendingHostPlayStep->warmupFrames;
                    // Zero-dt tick reconciles systems (e.g. async ParticleEffectAsset load) without advancing time.
                    if (const auto &runtimeWorld = playSession.GetWorld()) {
                        runtimeWorld->Tick(0.0f);
                    }
                } else if (pendingHostPlayStep->remainingSeconds > 1e-6f) {
                    const float chunk = std::min(pendingHostPlayStep->remainingSeconds, pendingHostPlayStep->fixedDt * 4.0f);
                    if (!playSession.Step(chunk, pendingHostPlayStep->fixedDt)) {
                        completedStepDone = std::move(pendingHostPlayStep->done);
                        completedStepOk   = false;
                        completedStepErr  = "PlaySession step failed";
                        pendingHostPlayStep.reset();
                    } else {
                        pendingHostPlayStep->remainingSeconds = std::max(0.0f, pendingHostPlayStep->remainingSeconds - chunk);
                    }
                } else if (pendingHostPlayStep->settleFrames > 0u) {
                    // Let renderer finish async texture/shader uploads on the frozen Paused frame before returning.
                    --pendingHostPlayStep->settleFrames;
                } else {
                    completedStepDone = std::move(pendingHostPlayStep->done);
                    pendingHostPlayStep.reset();
                }
                shell.SetPlayState(playSession.GetState());
            } else {
                playSession.Tick(delta);
            }
            if (viewportController) {
                viewportController->SetEditing(playSession.GetState() == PlayState::Editing);
                if (!shell.IsPanelInputActive("viewport"))
                    viewportController->Cancel();
                if (displayedViewportSpeed != viewportController->settings.speed)
                    RefreshViewportSpeedAction();
                renderer.SetPickContext(viewportController->PickContext());
                const auto &theme = GetDefaultUiTheme();
                renderer.SetSelection(viewportController->SelectedActors(), {theme.colors.selectionOutline, theme.colors.selectionOccluded,
                                                                             theme.metrics.selectionWidth, theme.metrics.selectionMarkerRadius});
                renderer.SetEditorCamera(viewportController->IsEditing() ? std::optional{viewportController->camera} : std::nullopt);
                renderer.SetFallbackCamera(viewportController->camera);
                if (!viewportController->Error().empty() && viewportController->Error() != viewportError) {
                    viewportError = viewportController->Error();
                    LOG_W(TAG, "%s", viewportError.c_str());
                }
            }
            // Reflect document edits (-> title/status dirty marker).
            RefreshDocumentInfo();
            auto *displayWorld = playSession.GetWorld() ? playSession.GetWorld().Get() : worldDocument ? worldDocument->GetWorld() : nullptr;
            EditorWorldContext::Get()->SetWorld(displayWorld, !hubMode && playSession.GetState() == PlayState::Editing && worldDocument &&
                                                                  worldDocument->AllowsDirectWorldEditing());
            renderer.SetWorld(displayWorld);
            if (displayWorld != nullptr && displayWorld->FindStreaming() != nullptr && displayWorld->FindStreaming()->GetCellCount() > 0) {
                if (cameraTour.active && !cameraTour.finished) {
                    UpdateCameraTour(displayWorld);
                    if (viewportController) {
                        renderer.SetEditorCamera(viewportController->IsEditing() ? std::optional{viewportController->camera} : std::nullopt);
                        renderer.SetFallbackCamera(viewportController->camera);
                    }
                }
                if (const auto focusPos = renderer.GetActiveCameraPosition()) {
                    const auto t0 = std::chrono::steady_clock::now();
                    displayWorld->GetStreaming().UpdateSpatial(*focusPos, WorldStreamingPolicy{});
                    if (playSession.GetState() == PlayState::Editing) {
                        displayWorld->GetStreaming().Tick();
                    }
                    cameraTour.lastStreamingMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                }
            } else if (cameraTour.active && !cameraTour.finished && displayWorld != nullptr) {
                UpdateCameraTour(displayWorld);
                if (viewportController) {
                    renderer.SetEditorCamera(viewportController->IsEditing() ? std::optional{viewportController->camera} : std::nullopt);
                    renderer.SetFallbackCamera(viewportController->camera);
                }
            }
            const auto rt0 = std::chrono::steady_clock::now();
            renderer.Tick(delta);
            cameraTour.lastRendererTickMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rt0).count();
            if (completedStepDone) {
                completedStepDone(completedStepOk, std::move(completedStepErr));
            }
        } else {
            auto *displayWorld = playSession.GetWorld() ? playSession.GetWorld().Get() : worldDocument ? worldDocument->GetWorld() : nullptr;
            EditorWorldContext::Get()->SetWorld(displayWorld, false);
            renderer.SetWorld(displayWorld);
            renderer.Tick(delta);
        }
        if (viewportController) {
            viewportController->ProcessPicking();
            const auto preparation = renderer.GetScenePreparationStatus();
            shell.SetInteractionStatus(!viewportController->Error().empty()           ? viewportController->Error()
                                       : !sceneStatus.empty()                         ? sceneStatus
                                       : !preparation.empty()                         ? preparation
                                       : worldDocument && worldDocument->IsReadOnly() ? worldDocument->GetReadOnlyReason()
                                                                                      : "");
        }

        // Coalesced end-of-frame auto-save: only after a committed layout edit.
        if (!hubMode && shell.IsBuilt() && shell.ConsumeLayoutDirty() && !layoutPath.empty()) {
            LayoutPersistence::Save(layoutModel, layoutPath);
        }
    }

    void SandboxModule::Shutdown()
    {
        EditorCore::GetCommandService().SetHistoryDispatcher({});
        EditorCore::GetCommandService().SetExecutionDispatcher({});
        CancelSceneActions();
        if (!pendingHostCaptures.empty()) {
            auto pending = std::move(pendingHostCaptures);
            pendingHostCaptures.clear();
            for (auto &req : pending) {
                if (req.done) {
                    req.done(false, "editor shutting down", 0, 0);
                }
            }
        }
        if (pendingHostPlayStep.has_value()) {
            auto done = std::move(pendingHostPlayStep->done);
            pendingHostPlayStep.reset();
            if (done) {
                done(false, "editor shutting down");
            }
        }
        EditorHostServiceRegistry::Get()->ClearServices();
        EditorHostServiceRegistry::Get()->SetProjectRoot({});
        if (worldEditor)
            worldEditor->SetStructureDispatcher({});
        EditorWorldContext::Get()->Clear();
        StopPlay();
        shell.SetWorldDocument(nullptr);
        BindWorldEditor(nullptr);
        renderer.SetInputLostCallback({});
        renderer.SetSurfaceCloseGuard({});
        renderer.SetEditorCamera(std::nullopt);
        renderer.SetFallbackCamera(std::nullopt);
        CancelProjectCreation();
        // Flush any pending layout edit before teardown.
        if (!hubMode && shell.IsBuilt() && shell.ConsumeLayoutDirty() && !layoutPath.empty()) {
            LayoutPersistence::Save(layoutModel, layoutPath);
        }
        mouseBinder.Reset();
        keyBinder.Reset();
        projectLock.Release();
        hubView = nullptr;
        browser = nullptr;
        hubContext.reset();
        shell.SetPreferences(nullptr, {});
        shell.SetPreferencesPersistence(nullptr);
        preferencePersistence.reset();
        projectPreferencePersistence.reset();
        ProjectEditorSettings::Get()->SetReady(false);
        preferencePages.reset();
        if (!hubMode) {
            for (const auto &id : opinionActions)
                EditorActionRegistry::Get()->Remove("global", id);
            opinionActions.clear();
            for (const auto &id : creationActions)
                EditorActionRegistry::Get()->Remove("global", id);
            creationActions.clear();
            for (const auto &id : builtinCreators)
                EditorActorCreation::Get()->UnRegisterCreation(id);
            builtinCreators.clear();
            extensionHost.UnregisterAll();
            logService.Uninstall();
        }
        if (initialized) {
            renderer.Shutdown();
        }
        worldDocument.reset();
        sceneDocuments.CloseAll();
        sceneType.clear();
        sceneContext = {};
        initialized  = false;
    }

} // namespace sky::editor
