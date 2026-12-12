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
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/asset/EditorAssetEditor.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/extension/DefaultEditorExtension.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/extension/EditorExtensionRegistry.h>
#include <editor/core/layout/LayoutPersistence.h>
#include <editor/core/preferences/FilePreferenceStorage.h>
#include <editor/core/preferences/ProjectEditorSettings.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/ReflectionDemoTypes.h>
#include <editor/core/resource/SandboxResources.h>
#include <editor/ui/UiTheme.h>
#include <framework/application/ModuleManager.h>

#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/DerivedDataCache.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/platform/PlatformBase.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/window/NativeWindowManager.h>
#include <framework/world/ComponentFactory.h>

#include <core/archive/StreamArchive.h>
#include <ui/IUITextureRegistry.h>
#include <ui/UILayout.h>
#include <ui/text/UITextSystem.h>
#include <ui/widgets/Image.h>

#include <core/file/FileSystem.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>

#include <nanosvg/nanosvg.h>
#include <nanosvg/nanosvgrast.h>

static const char *TAG = "SandboxModule";

namespace sky::editor {

    namespace {
        // Rasterizes an editor SVG icon into an RGBA8 image (nanosvg).
        bool RasterizeSvg(const std::string &path, uint32_t size, sky::ui::UIImageData &out)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return false;
            }
            std::string svg((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            if (svg.empty()) {
                return false;
            }
            NSVGimage *image = nsvgParse(svg.data(), "px", 96.0f);
            if (image == nullptr) {
                return false;
            }
            NSVGrasterizer *rasterizer = nsvgCreateRasterizer();
            out.width                  = size;
            out.height                 = size;
            out.pixels.assign(static_cast<std::size_t>(size) * size * 4u, 0);
            const float scale = static_cast<float>(size) / std::max(image->width, image->height);
            nsvgRasterize(rasterizer, image, 0.0f, 0.0f, scale, out.pixels.data(), static_cast<int>(size), static_cast<int>(size),
                          static_cast<int>(size * 4u));
            nsvgDeleteRasterizer(rasterizer);
            nsvgDelete(image);
            return true;
        }

        // The UI widgets (EditBox, ReflectedFormView, FileBrowserDialog) expect
        // virtual-key codes. Map the platform ScanCode enum (framework/window/
        // IWindowEvent.h) to VK once here so every consumer sees the same keys.
        std::uint32_t ScanCodeToVirtualKey(sky::ScanCode code)
        {
            switch (code) {
            case sky::ScanCode::KEY_A: return 'A';
            case sky::ScanCode::KEY_B: return 'B';
            case sky::ScanCode::KEY_C: return 'C';
            case sky::ScanCode::KEY_D: return 'D';
            case sky::ScanCode::KEY_E: return 'E';
            case sky::ScanCode::KEY_F: return 'F';
            case sky::ScanCode::KEY_G: return 'G';
            case sky::ScanCode::KEY_H: return 'H';
            case sky::ScanCode::KEY_I: return 'I';
            case sky::ScanCode::KEY_J: return 'J';
            case sky::ScanCode::KEY_K: return 'K';
            case sky::ScanCode::KEY_L: return 'L';
            case sky::ScanCode::KEY_M: return 'M';
            case sky::ScanCode::KEY_N: return 'N';
            case sky::ScanCode::KEY_O: return 'O';
            case sky::ScanCode::KEY_P: return 'P';
            case sky::ScanCode::KEY_Q: return 'Q';
            case sky::ScanCode::KEY_R: return 'R';
            case sky::ScanCode::KEY_S: return 'S';
            case sky::ScanCode::KEY_T: return 'T';
            case sky::ScanCode::KEY_U: return 'U';
            case sky::ScanCode::KEY_V: return 'V';
            case sky::ScanCode::KEY_W: return 'W';
            case sky::ScanCode::KEY_X: return 'X';
            case sky::ScanCode::KEY_Y: return 'Y';
            case sky::ScanCode::KEY_Z: return 'Z';
            case sky::ScanCode::KEY_0: return '0';
            case sky::ScanCode::KEY_1: return '1';
            case sky::ScanCode::KEY_2: return '2';
            case sky::ScanCode::KEY_3: return '3';
            case sky::ScanCode::KEY_4: return '4';
            case sky::ScanCode::KEY_5: return '5';
            case sky::ScanCode::KEY_6: return '6';
            case sky::ScanCode::KEY_7: return '7';
            case sky::ScanCode::KEY_8: return '8';
            case sky::ScanCode::KEY_9: return '9';
            case sky::ScanCode::KEY_RETURN: return 0x0D;
            case sky::ScanCode::KEY_ESCAPE: return 0x1B;
            case sky::ScanCode::KEY_BACKSPACE: return 0x08;
            case sky::ScanCode::KEY_TAB: return 0x09;
            case sky::ScanCode::KEY_SPACE: return 0x20;
            case sky::ScanCode::KEY_LEFT: return 0x25;
            case sky::ScanCode::KEY_RIGHT: return 0x27;
            case sky::ScanCode::KEY_UP: return 0x26;
            case sky::ScanCode::KEY_DOWN: return 0x28;
            case sky::ScanCode::KEY_HOME: return 0x24;
            case sky::ScanCode::KEY_END: return 0x23;
            case sky::ScanCode::KEY_DELETE: return 0x2E;
            default: return 0;
            }
        }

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
            uint32_t    screenshotFrame      = 60;
            uint32_t    gpuProfileFrames     = 0;
            uint32_t    gpuProfileWarmup     = 120;
            bool        play                 = false;
            bool        quitAfterScreenshot  = false;
            bool        quitAfterGpuProfile  = false;
            bool        gpuProfileValidation = false;
            bool        valid                = true;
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
            if (result.count("screenshot-frame") != 0u) {
                const unsigned long frame = std::strtoul(result["screenshot-frame"].as<std::string>().c_str(), nullptr, 10);
                if (frame > 0u) {
                    startup.screenshotFrame = static_cast<uint32_t>(std::min<unsigned long>(frame, 1000000u));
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
            startup.valid =
                readCount("gpu-profile-frames", 1u, startup.gpuProfileFrames) && readCount("gpu-profile-warmup", 0u, startup.gpuProfileWarmup);
            startup.gpuProfileValidation = result.count("gpu-profile-validation") != 0u;
            startup.quitAfterGpuProfile  = result.count("quit-after-gpu-profile") != 0u;
            if ((startup.quitAfterGpuProfile || startup.gpuProfileValidation || result.count("gpu-profile-warmup") != 0u) &&
                !startup.gpuProfileFrames)
                startup.valid = false;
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
        BindWorldEditor(nullptr);
        renderer.SetInputLostCallback({});
        CancelProjectCreation();
    }

    void SandboxModule::RegisterMeta()
    {
        RegisterEditorSettings(SerializationContext::Get());
        ViewportControlSettings::Reflect();
        refldemo::RegisterTypes(SerializationContext::Get());
    }

    bool SandboxModule::Init(const sky::StartArguments &args)
    {
        const StartupOptions startup = ParseStartupOptions(args);
        if (!startup.valid) {
            LOG_E(TAG, "Invalid GPU profile options: require frames in [1,10000] and optional warmup in [0,10000]");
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
        bool ok = false;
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
        }
        renderer.SetReadbackCallback([this](const sky::aurora::ViewportReadback &pixels) { SaveScreenshot(pixels); });
        renderer.SetRendererEventObserver([this](const sky::aurora::RendererEvent &event) {
            if (const auto *completed = std::get_if<sky::aurora::FrameCompleted>(&event); completed && completed->submissionSerial != 0)
                ++completedRenderFrames;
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

    std::string SandboxModule::WorldBasePath() const
    {
        if (!project.Dir().empty()) {
            return (std::filesystem::path(project.Dir()) / "assets").string();
        }
        const std::string cfg = Platform::Get() != nullptr ? Platform::Get()->GetUserConfigPath() : std::string{};
        return cfg.empty() ? std::string(".") : (std::filesystem::path(cfg) / "skyengine").string();
    }

    float SandboxModule::EffectiveUiScale() const
    {
        return ComputeEditorUiScale(systemUiScale, editorSettings.uiScale);
    }

    void SandboxModule::NewWorld()
    {
        StopPlay();
        // Open the "New World" create dialog (name + location).
        shell.OpenNewWorldDialog(WorldBasePath(), "main", [this](const std::string &path) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);

            BindWorldEditor(nullptr);
            worldDocument = std::make_unique<WorldDocument>(path);
            BindWorldEditor(worldDocument.get());
            worldDocument->Save(); // write the initial world file so it exists on disk
            shell.SetWorldDocument(worldDocument.get());
            shell.SetPanelVisible("config", true);
            RefreshDocumentInfo();
            LOG_I(TAG, "new world '%s'", path.c_str());
        });
    }

    void SandboxModule::OpenWorld()
    {
        StopPlay();

        FileBrowserRequest request;
        request.mode      = FileBrowserMode::OPEN_FILE;
        request.title     = "Open World";
        request.directory = WorldBasePath();
        request.filters   = {{"World (*.world)", {"world"}}};

        shell.OpenFileBrowser(request, [this](const FileBrowserResult &result) {
            if (result.accepted) {
                OpenWorldPath(result.path);
            }
        });
    }

    void SandboxModule::OpenWorldPath(const std::string &path)
    {
        StopPlay();
        auto document = std::make_unique<WorldDocument>(path);
        if (!document->Load()) {
            LOG_W(TAG, "failed to load world '%s': %s", path.c_str(), document->GetLastError().c_str());
            return;
        }
        BindWorldEditor(nullptr);
        worldDocument = std::move(document);
        BindWorldEditor(worldDocument.get());
        shell.SetWorldDocument(worldDocument.get());
        shell.SetPanelVisible("config", true);
        RefreshDocumentInfo();
        LOG_I(TAG, "opened world '%s'", path.c_str());
    }

    void SandboxModule::OpenAssetById(const sky::Uuid &id)
    {
        auto       *catalog = EditorAssetCatalog::Get();
        std::string type;
        if (catalog != nullptr && catalog->GetType(id, type)) {
            if (auto *editor = EditorAssetEditorRegistry::Get()->Find(type); editor != nullptr) {
                // Load the asset's data through the product-based loader (on-demand cook);
                // never read source files.
                AssetManager::Get()->LoadAsset(id);
                editor->Open(id);
                return;
            }
        }
        // No type-specific editor: open the generic asset viewer widget.
        shell.OpenAssetViewer(id);
    }

    void SandboxModule::SaveWorld()
    {
        if (viewportController)
            viewportController->Cancel();
        if (worldDocument == nullptr) {
            LOG_W(TAG, "save: no world open");
            return;
        }
        if (worldDocument->Save()) {
            LOG_I(TAG, "saved world");
            RefreshDocumentInfo();
        } else {
            LOG_W(TAG, "failed to save world");
        }
    }

    void SandboxModule::SaveScreenshot(const sky::aurora::ViewportReadback &pixels)
    {
        LOG_I(TAG, "scene readback received: %ux%u (%zu bytes, path '%s')", pixels.extent.width, pixels.extent.height, pixels.bytes.size(),
              screenshotPath.c_str());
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

    void SandboxModule::BindWorldEditor(WorldDocument *document)
    {
        if (viewportController)
            viewportController->Bind(document);
        if (worldEditor)
            worldEditor->Bind(document);
    }

    void SandboxModule::SetGizmoVisualProvider(std::shared_ptr<const IGizmoVisualProvider> provider)
    {
        gizmoVisualProvider = std::move(provider);
        if (viewportController)
            viewportController->SetVisualProvider(gizmoVisualProvider);
    }

    void SandboxModule::RefreshViewportSpeedAction()
    {
        viewportController->settings.Normalize();
        displayedViewportSpeed = viewportController->settings.speed;
        EditorAction action;
        action.id     = "viewport.settings";
        action.label  = "Camera speed: " + std::to_string(viewportController->settings.speed) + " units/s - Controls";
        action.icon   = "camera-speed";
        action.group  = EditorGroup::Navigation;
        action.menu   = EditorMenu::View;
        action.order  = 41;
        action.invoke = [this]() {
            viewportController->Cancel();
            shell.SetPanelVisible("viewport.controls", true);
        };
        EditorActionRegistry::Get()->Add(std::move(action));
    }

    void SandboxModule::RegisterViewportActions()
    {
        const auto eligible = [this]() {
            return viewportController->IsEditing() && shell.IsPanelInputActive("viewport") &&
                   (!viewportController->HasGesture() || viewportController->HasPendingPick());
        };
        const auto add = [this, eligible](const char *id, const char *label, const char *icon, const char *key, int order,
                                          std::function<void()> invoke, std::function<bool()> checked = {}) {
            EditorAction action;
            action.id                  = id;
            action.label               = label;
            action.icon                = icon;
            action.group               = EditorGroup::Viewport;
            action.menu                = EditorMenu::View;
            action.submenu             = "Viewport";
            action.order               = order;
            action.enabled             = [this]() { return viewportController->IsEditing(); };
            action.invoke              = std::move(invoke);
            action.accelerator         = key;
            action.checkable           = static_cast<bool>(checked);
            action.checked             = std::move(checked);
            action.acceleratorEligible = eligible;
            EditorActionRegistry::Get()->Add(std::move(action));
        };
        struct ToolAction {
            const char *id, *label, *icon, *key;
            GizmoTool   tool;
        };
        for (const auto &entry : {ToolAction{"viewport.select", "Select (Q)", "select", "Q", GizmoTool::SELECT},
                                  ToolAction{"viewport.translate", "Translate (W)", "translate", "W", GizmoTool::TRANSLATE},
                                  ToolAction{"viewport.rotate", "Rotate (E)", "rotate", "E", GizmoTool::ROTATE},
                                  ToolAction{"viewport.scale", "Scale (R)", "scale", "R", GizmoTool::SCALE}}) {
            const auto tool = entry.tool;
            add(
                entry.id, entry.label, entry.icon, entry.key, 20 + static_cast<int>(tool), [this, tool]() { viewportController->SetTool(tool); },
                [this, tool]() { return viewportController->GetTool() == tool; });
        }
        add(
            "viewport.space", "Local coordinates (X)", "coordinates", "X", 25, [this]() { viewportController->ToggleSpace(); },
            [this]() { return viewportController->IsLocal(); });
        auto space    = *EditorActionRegistry::Get()->Find("viewport.space");
        space.enabled = [this]() { return viewportController->IsEditing() && viewportController->GetTool() != GizmoTool::SCALE; };
        EditorActionRegistry::Get()->Add(std::move(space));
        add(
            "viewport.snap", "Snap (G)", "snap", "G", 26, [this]() { viewportController->ToggleSnap(); },
            [this]() { return viewportController->IsSnapping(); });
        EditorAction focus;
        focus.id                  = "viewport.focus";
        focus.label               = "Focus selection (F)";
        focus.icon                = "focus";
        focus.group               = EditorGroup::Viewport;
        focus.order               = 27;
        focus.enabled             = [this]() { return viewportController->CanTransform(); };
        focus.invoke              = [this]() { viewportController->FocusSelection(); };
        focus.accelerator         = "F";
        focus.acceleratorEligible = eligible;
        EditorActionRegistry::Get()->Add(std::move(focus));
        EditorAction cancel;
        cancel.id                  = "viewport.cancel";
        cancel.label               = "Cancel viewport gesture";
        cancel.enabled             = [this]() { return viewportController->HasGesture(); };
        cancel.invoke              = [this]() { viewportController->Cancel(); };
        cancel.accelerator         = "Esc";
        cancel.acceleratorEligible = [this]() { return shell.IsPanelInputActive("viewport") && viewportController->HasGesture(); };
        EditorActionRegistry::Get()->Add(std::move(cancel));
        for (const bool faster : {false, true}) {
            EditorAction speed;
            speed.id     = faster ? "viewport.faster" : "viewport.slower";
            speed.label  = faster ? "Increase camera speed" : "Decrease camera speed";
            speed.icon   = faster ? "speed-up" : "speed-down";
            speed.group  = EditorGroup::Navigation;
            speed.order  = faster ? 42 : 40;
            speed.invoke = [this, faster]() {
                const float   value = std::clamp(viewportController->settings.speed * (faster ? 2.f : .5f), .01f, 1000.f);
                PropertyModel model(PropertyObject{&viewportController->settings, GetTypeNode(TypeInfo<ViewportControlSettings>::RegisteredId())});
                for (const auto &property : model.GetDescriptors()) {
                    if (property.GetName() == "speed") {
                        viewportSettingsCommands.Execute(property.MakeEditCommand(Any(value)));
                        break;
                    }
                }
                RefreshViewportSpeedAction();
                EditorCore::GetPropertyChanges().Notify();
            };
            EditorActionRegistry::Get()->Add(std::move(speed));
        }
        RefreshViewportSpeedAction();
    }

    void SandboxModule::CloseWorld()
    {
        EditorWorldContext::Get()->Clear();
        if (viewportController)
            viewportController->Cancel();
        if (worldDocument == nullptr) {
            LOG_W(TAG, "close: no world open");
            return;
        }
        StopPlay();
        if (worldDocument->IsDirty()) {
            worldDocument->Save();
        }
        // Detach from the shell before destroying so the config panel never sees
        // a dangling document pointer.
        shell.SetWorldDocument(nullptr);
        BindWorldEditor(nullptr);
        worldDocument.reset();
        RefreshDocumentInfo();
        LOG_I(TAG, "closed world");
    }

    void SandboxModule::Quit()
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
        if (worldDocument != nullptr && worldDocument->IsDirty()) {
            worldDocument->Save();
        }
        if (auto *system = Interface<ISystemNotify>::Get()->GetApi()) {
            system->SetExit();
        }
    }

    void SandboxModule::StopPlay()
    {
        if (playSession.Stop()) {
            shell.SetPlayState(playSession.GetState());
            LOG_I(TAG, "PIE stopped");
        }
    }

    void SandboxModule::RefreshDocumentInfo()
    {
        const bool dirty      = worldDocument != nullptr && worldDocument->IsDirty();
        const bool docChanged = worldDocument.get() != lastDocPtr;
        if (docInfoApplied && !docChanged && dirty == lastDocDirty) {
            return;
        }
        lastDocPtr     = worldDocument.get();
        lastDocDirty   = dirty;
        docInfoApplied = true;

        const std::string name = (worldDocument != nullptr) ? std::filesystem::path(worldDocument->GetPath()).filename().string() : std::string{};
        shell.SetDocumentInfo(name, dirty);
    }

    bool SandboxModule::RegisterPreferencePages()
    {
        if (!preferencePages) {
            preferencePages = std::make_unique<BuiltinPreferencePages>(*PreferencePageRegistry::Get());
        }
        const auto result = preferencePages->Bind(generalSettings, editorSettings, renderingSettings, [this] {
            uiScale = EffectiveUiScale();
            shell.SetUserUiScale(editorSettings.uiScale);
            return PreferenceResult{};
        });
        if (!result.Succeeded()) {
            LOG_E(TAG, "could not register preference page %s: %s", result.pageId.c_str(), result.message.c_str());
        }
        return result.Succeeded();
    }

    std::string SandboxModule::PreferencePath() const
    {
        const std::string layout = LayoutPersistence::GetDefaultPath();
        const std::size_t slash  = layout.find_last_of("/\\");
        if (slash == std::string::npos) {
            return {};
        }
        return layout.substr(0, slash + 1) + "editor-preferences.json";
    }

    void SandboxModule::LoadPreferences()
    {
        preferencePersistence = std::make_shared<PreferencesPersistence>(std::make_shared<FilePreferenceStorage>(PathFromUtf8(PreferencePath())));
        const auto result     = preferencePersistence->Load(*PreferencePageRegistry::Get());
        if (result.code == PreferenceCode::NotFound) {
            return;
        }
        if (!result.Succeeded()) {
            LOG_E(TAG, "could not load preferences %s/%s: %s", result.pageId.c_str(), result.path.c_str(), result.message.c_str());
        }
    }

    bool SandboxModule::BuildEditor(std::string &error)
    {
        if (!RegisterPreferencePages()) {
            error = "Could not register editor preference pages";
            return false;
        }
        // Mount the project workspace (writable) + engine bundle (read-only) into
        // the authoring asset DB, mirroring the legacy editor. Paths are relative
        // to each side's `assets/` root.
        if (!project.Dir().empty()) {
            sky::NativeFileSystemPtr workFs   = new sky::NativeFileSystem(project.Dir());
            sky::NativeFileSystemPtr engineFs = new sky::NativeFileSystem(Platform::Get()->GetBundlePath());
            sky::AssetDataBase::Get()->SetEngineFs(engineFs);
            sky::AssetDataBase::Get()->SetWorkSpaceFs(workFs->CreateSubSystem("assets", true));
            if (const auto failure = AssetDataBase::Get()->Load(); !failure.Succeeded()) {
                error = "Failed to scan assets at " + failure.errors.front().path.GetStr() + ": " + failure.errors.front().code.message();
                sky::AssetDataBase::Get()->Reset();
                sky::AssetDataBase::Get()->SetWorkSpaceFs({});
                sky::AssetDataBase::Get()->SetEngineFs({});
                return false;
            }
            sky::AssetManager::Get()->SetWorkFileSystem(workFs);
            sky::AssetManager::Get()->SetSourceCatalog(sky::AssetDataBase::Get());

            // Cook setup: load the project's build presets and register its product bundles, then
            // select the host platform so cook targets resolve from the platform presets.
            auto *builderMgr = sky::AssetBuilderManager::Get();
            builderMgr->SetEngineFs(engineFs);
            if (!builderMgr->SetWorkSpaceFs(workFs)) {
                error = "Failed to read asset cook configuration.";
                return false;
            }

            std::string platform = sky::Platform::GetPlatformNameByType(sky::Platform::Get()->GetType());
            std::transform(platform.begin(), platform.end(), platform.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            auto cookConfig = builderMgr->GetCookConfig();
            cookConfig.SetActivePlatform(platform);
            builderMgr->SetCookConfig(std::move(cookConfig));

            // Project export presets (`export_presets.json`), edited by the reflected panel.
            const std::filesystem::path presetsPath = std::filesystem::path(project.Dir()) / "export_presets.json";
            exportPresets                           = std::make_unique<sky::ExportPresets>();
            if (exportPresets->Load(presetsPath.string())) {
                shell.SetExportPresets(exportPresets.get(), presetsPath.string());
            } else {
                exportPresets.reset();
            }
        }

        // EditorCore services + default panels (registered through the extension host) + default
        // layout. Plugin editor modules staged their extensions during Init; drain them first.
        // Clear the action registry BEFORE extensions register so actions they add from
        // EditorExtension::Register() are not wiped by the host's built-in action setup below.
        EditorActionRegistry::Get()->Clear();
        for (auto &extension : EditorExtensionRegistry::Get()->TakeAll()) {
            extensionHost.Add(std::move(extension));
        }
        extensionHost.Add(std::make_unique<DefaultEditorExtension>(panelRegistry));
        extensionHost.RegisterAll();
        projectPreferencePersistence =
            std::make_shared<PreferencesPersistence>(std::make_shared<FilePreferenceStorage>(PathFromUtf8(project.ConfigsDir()) / "editor.json"));
        const auto projectSettingsResult = projectPreferencePersistence->Load(ProjectEditorSettings::Get()->Pages());
        const bool defaultsReady         = projectSettingsResult.Succeeded() || projectSettingsResult.code == PreferenceCode::NotFound;
        ProjectEditorSettings::Get()->SetReady(defaultsReady);
        if (!defaultsReady)
            LOG_E(TAG, "Project settings could not be loaded. Repair %s/editor.json and restart the editor; Apply preserves invalid files: %s",
                  project.ConfigsDir().c_str(), projectSettingsResult.message.c_str());
        builtinCreators = RegisterBuiltinActorCreators();
        EditorAction projectSettingsAction;
        projectSettingsAction.id     = "project.settings";
        projectSettingsAction.label  = "Project Settings...";
        projectSettingsAction.menu   = EditorMenu::File;
        projectSettingsAction.order  = 5;
        projectSettingsAction.invoke = [this] {
            shell.OpenProjectSettings(&ProjectEditorSettings::Get()->Pages(), projectPreferencePersistence,
                                      [] { ProjectEditorSettings::Get()->SetReady(true); });
        };
        EditorActionRegistry::Get()->Add(std::move(projectSettingsAction));

        // Default: Outliner (left) | Viewport (center) | Inspector (right), with a bottom dock
        // for the asset browser + output log (Unity/Godot/O3DE place the asset browser at the
        // bottom). The Reflection Demo panel opens from Help > Demo (see EditorShell).
        layoutModel.SetDefault({"outliner"});
        layoutModel.Tabify("config", "outliner");         // world config shares the Outliner dock
        layoutModel.Tabify("export-presets", "outliner"); // export presets share the Outliner dock
        layoutModel.SplitPanel("outliner", SplitOrientation::HORIZONTAL, "viewport");
        layoutModel.SplitPanel("viewport", SplitOrientation::HORIZONTAL, "inspector");
        layoutModel.SplitPanel("viewport", SplitOrientation::VERTICAL, "outputlog");
        // Bottom dock (created above): asset browser + console share the Output Log dock.
        layoutModel.Tabify("console", "outputlog");
        layoutModel.Tabify("assets", "outputlog");

        // SplitPanel nests by halving, which leaves the Outliner too wide and the bottom dock
        // half the center column. Set explicit ratios for a balanced UE/Blender-like layout.
        if (auto *rootSplit = static_cast<SplitNode *>(layoutModel.GetRoot())) {
            if (rootSplit->children.size() == 2 && IsSplit(rootSplit->children[1].get())) {
                rootSplit->ratios = {0.22f, 0.78f}; // outliner | rest
                auto *inner       = static_cast<SplitNode *>(rootSplit->children[1].get());
                if (inner->children.size() == 2) {
                    inner->ratios = {0.68f, 0.32f}; // (viewport/outputlog) | inspector
                    // The vertical split nests the viewport over the bottom dock (asset browser +
                    // console); without this it defaults to a half-height dock.
                    if (IsSplit(inner->children[0].get())) {
                        auto *center = static_cast<SplitNode *>(inner->children[0].get());
                        if (center->orientation == SplitOrientation::VERTICAL && center->children.size() == 2) {
                            center->ratios = {0.75f, 0.25f}; // viewport | bottom dock
                        }
                    }
                }
            }
        }

        // Snapshot the built-in default so View > Reset Layout restores it.
        layoutModel.CaptureDefault();

        // Per-user layout: restore a saved arrangement when present/valid, else
        // keep the default built above.
        layoutPath = LayoutPersistence::GetDefaultPath();
        if (!layoutPath.empty()) {
            std::vector<std::string> layoutWarnings;
            if (LayoutPersistence::Load(layoutPath, layoutModel, &panelRegistry, &layoutWarnings)) {
                LOG_I(TAG, "restored editor layout from %s", layoutPath.c_str());
            }
        }

        shell.SetTextSystem(renderer.GetTextSystem());

        // Register editor SVG icons as textures (see ui-standards.md): scan the built-in `icons/`
        // root plus every root an editor extension declares via GetIconDirectories(), rasterizing
        // each `*.svg` and keying it by file stem.
        if (sky::ui::UITextSystem *text = renderer.GetTextSystem()) {
            if (sky::ui::IUITextureRegistry *registry = text->GetSharedRegistry()) {
                std::vector<std::string> iconDirs;
                for (const auto &extension : extensionHost.GetExtensions()) {
                    const std::vector<std::string> declared = extension->GetIconDirectories();
                    iconDirs.insert(iconDirs.end(), declared.begin(), declared.end());
                }
                for (const std::string &dir : iconDirs) {
                    std::error_code             ec;
                    const std::filesystem::path root = SandboxResources::Resolve(dir);
                    if (!std::filesystem::is_directory(root, ec)) {
                        continue;
                    }
                    for (const std::filesystem::directory_entry &entry : std::filesystem::directory_iterator(root, ec)) {
                        if (!entry.is_regular_file(ec) || entry.path().extension() != ".svg") {
                            continue;
                        }
                        sky::ui::UIImageData image;
                        if (RasterizeSvg(entry.path().string(), 48u, image)) {
                            shell.SetIcon(entry.path().stem().string(), registry->RegisterTexture(image));
                        }
                    }
                }
            }
        }

        shell.SetLayout(&layoutModel);
        shell.SetPanelRegistry(&panelRegistry);
        shell.SetSelection(&selection);
        worldEditor        = std::make_unique<WorldEditorState>(selection, &extensionHost);
        viewportController = std::make_shared<ViewportController>(selection, EditorCore::GetCommandService(), EditorCore::GetPropertyChanges());
        viewportController->SetPicker(renderer.GetViewportPicker());
        viewportController->SetVisualProvider(gizmoVisualProvider);
        renderer.SetInputLostCallback([this]() {
            viewportAlt = false;
            viewportController->Cancel();
            shell.ResetInput();
        });
        shell.SetPropertySource(worldEditor.get());

        // Asset browser: the shell reads the (cross-DLL singleton) catalog and routes asset
        // actions back through the action registry.
        shell.SetAssetCatalog(sky::editor::EditorAssetCatalog::Get());
        shell.SetAssetActionHandler([this](const std::string &id) { return shell.InvokeAction(id); });
        shell.SetAssetRenameHandler([](const std::string &from, const std::string &to) {
            if (auto *catalog = EditorAssetCatalog::Get(); catalog != nullptr) {
                AssetMutationService::Get()->Move(from, to); // same API backs both rename and move
            }
        });
        shell.SetAssetOpenHandler([this](const sky::Uuid &id) { OpenAssetById(id); });
        shell.SetStatusInfo(project.name, rhiName, "Edit");
        // A closed floating window re-docks its panel into the main window.
        renderer.SetSurfaceClosedCallback([this](const std::string &panelId) { shell.DockFloatingPanel(panelId, "viewport", DockPosition::CENTER); });
        renderer.SetSurfaceCloseGuard([this](uint32_t surface) {
            if (shell.RequestCloseAssetTool(surface))
                return false;
            if (surface != 0)
                return true;
            Quit();
            return false;
        });
        shell.SetAssetToolHost(
            [this](const std::string &title) {
                const auto &metrics = GetDefaultUiTheme().metrics;
                const auto  id      = renderer.CreateSurface(title, int(metrics.controlPad * 12), int(metrics.controlPad * 12),
                                                             uint32_t(metrics.fieldWidth * 6), uint32_t(metrics.rowHeight * 35));
                if (id)
                    shell.SetSurfaceScale(id, renderer.SurfaceDpiScale(id));
                return id;
            },
            [this](uint32_t surface) { renderer.DestroySurface(surface); });
        renderer.SetSurfaceGeometryCallback(
            [this](const std::string &panelId, float x, float y, float w, float h) { shell.SetFloatingGeometry(panelId, x, y, w, h); });

        sky::DerivedDataCache::Get().SetRoot(SandboxResources::CacheRoot());
        InstallUiIconBuilder();
        shell.SetLogService(&logService);
        shell.SetCommandController(&commandController);

        shell.SetUiScale(systemUiScale);
        LoadPreferences();
        uiScale = EffectiveUiScale();
        shell.SetUserUiScale(editorSettings.uiScale);
        shell.SetPreferencesPersistence(preferencePersistence);
        shell.SetPreferences(PreferencePageRegistry::Get(), {});
        // Play-In-Editor: the session duplicates the edit world and ticks it.
        playSession.SetWorldFactory([this]() -> sky::WorldPtr {
            if (!worldDocument)
                return nullptr;
            auto world = worldDocument->CreatePlayWorld();
            if (!world)
                LOG_E(TAG, "Cannot start Play: %s", worldDocument->GetLastError().c_str());
            return world;
        });

        // The window title reflects the open world + dirty marker (see
        // docs/editor/play-in-editor.md / editor-framework-status.md).
        shell.SetTitleHandler([](const std::string &title) {
            if (auto *window = sky::NativeWindowManager::Get()->GetMainWindow()) {
                window->SetTitle(title);
            }
        });
        RefreshDocumentInfo();

        // Editor actions: the toolbar, menus, and keyboard shortcuts all drive
        // these by id (see docs/editor/editor-toolbar.md). Plugins contribute
        // through EditorActionRegistry in their EditorExtension::Register()
        // (the registry was cleared before extensions registered, above).
        EditorActionRegistry *actions = EditorActionRegistry::Get();
        actions->Add({.id = "file.new", .label = "New World...", .menu = EditorMenu::File, .order = 0, .invoke = [this]() { NewWorld(); }});
        actions->Add({.id     = "file.open",
                      .label  = "Open World...",
                      .icon   = "open",
                      .group  = EditorGroup::File,
                      .menu   = EditorMenu::File,
                      .order  = 1,
                      .invoke = [this]() { OpenWorld(); }});
        actions->Add({.id          = "file.save",
                      .label       = "Save World",
                      .icon        = "save",
                      .group       = EditorGroup::File,
                      .menu        = EditorMenu::File,
                      .order       = 2,
                      .invoke      = [this]() { SaveWorld(); },
                      .accelerator = "Ctrl+S"});
        actions->Add({.id          = "file.close",
                      .label       = "Close World",
                      .menu        = EditorMenu::File,
                      .order       = 3,
                      .invoke      = [this]() { CloseWorld(); },
                      .accelerator = "Ctrl+W"});
        actions->Add({.id = "file.quit", .label = "Quit", .menu = EditorMenu::File, .order = 9, .invoke = [this]() { Quit(); }});
        RefreshActorCreationActions();
        for (const auto &[group, types] : ComponentFactory::Get()->GetTypes()) {
            for (const auto &component : types) {
                const auto type = component.typeId;
                actions->Add(
                    {.id      = "scene.component.add." + type.ToString(),
                     .label   = std::string(component.name),
                     .menu    = EditorMenu::Edit,
                     .submenu = "Add Component",
                     .order   = 29,
                     .enabled = [this, type]() { return playSession.GetState() == PlayState::Editing && worldEditor->CanAddComponent(type); },
                     .invoke  = [this, type]() { worldEditor->RequestAddComponent(type); }});
            }
        }
        actions->Add({.id    = "scene.delete",
                      .label = "Delete Scene Object",
                      .menu  = EditorMenu::Edit,
                      .order = 30,
                      .enabled =
                          [this]() {
                              return worldDocument && !selection.IsEmpty() && selection.GetSelection().front().type == SelectionType::ENTITY &&
                                     playSession.GetState() == PlayState::Editing;
                          },
                      .invoke =
                          [this]() {
                              viewportController->Cancel();
                              worldEditor->DeleteSelection();
                          },
                      .accelerator = "Delete"});
        actions->Add({.id          = "edit.undo",
                      .label       = "Undo",
                      .icon        = "undo",
                      .group       = EditorGroup::History,
                      .menu        = EditorMenu::Edit,
                      .order       = 0,
                      .enabled     = [this]() { return shell.ActiveCommands().CanUndo() || viewportController->HasGesture(); },
                      .invoke      = [this]() { shell.ActiveCommands().Undo(); },
                      .accelerator = "Ctrl+Z"});
        actions->Add({.id          = "edit.redo",
                      .label       = "Redo",
                      .icon        = "redo",
                      .group       = EditorGroup::History,
                      .menu        = EditorMenu::Edit,
                      .order       = 1,
                      .enabled     = [this]() { return shell.ActiveCommands().CanRedo() || viewportController->HasGesture(); },
                      .invoke      = [this]() { shell.ActiveCommands().Redo(); },
                      .accelerator = "Ctrl+Y, Ctrl+Shift+Z"});
        actions->Add(
            {.id = "view.reset", .label = "Reset Layout", .menu = EditorMenu::View, .order = 5, .invoke = [this]() { shell.ResetLayout(); }});
        actions->Add({.id = "view.assets", .label = "Assets", .menu = EditorMenu::View, .order = 4, .invoke = [this]() {
                          shell.SetPanelVisible("assets", true);
                      }});
        actions->Add({.id = "help.demo", .label = "Demo", .menu = EditorMenu::Help, .order = 0, .invoke = [this]() {
                          shell.SetPanelVisible("refldemo", true);
                      }});
        actions->Add(
            {.id = "help.about", .label = "About", .menu = EditorMenu::Help, .order = 1, .invoke = []() { LOG_I(TAG, "SkyEngine Editor"); }});

        // Asset browser actions. Enablement is driven by the current asset selection + mount
        // writability, so the toolbar, menus, shortcuts, and the panel context menu agree.
        {
            EditorAssetCatalog *assetCatalog  = EditorAssetCatalog::Get();
            auto                selectedAsset = [this]() -> sky::Uuid {
                for (const auto &item : selection.GetSelection()) {
                    if (item.type == SelectionType::ASSET) {
                        return item.id;
                    }
                }
                return {};
            };
            auto selectedWritable = [this, assetCatalog]() -> bool {
                for (const auto &item : selection.GetSelection()) {
                    if (item.type != SelectionType::ASSET) {
                        continue;
                    }
                    EditorAssetItem entry;
                    if (assetCatalog != nullptr && assetCatalog->Find(item.id, entry)) {
                        return entry.writable;
                    }
                }
                return false;
            };
            auto selectedItem = [this, assetCatalog]() -> EditorAssetItem {
                for (const auto &item : selection.GetSelection()) {
                    if (item.type != SelectionType::ASSET) {
                        continue;
                    }
                    EditorAssetItem entry;
                    if (assetCatalog != nullptr && assetCatalog->Find(item.id, entry)) {
                        return entry;
                    }
                }
                return {};
            };

            // Global Assets menu: only collection-scoped operations (no current selection needed).
            actions->Add({.id = "asset.refresh", .label = "Refresh", .menu = EditorMenu::Assets, .order = 0, .invoke = [assetCatalog]() {
                              if (assetCatalog != nullptr) {
                                  assetCatalog->Refresh();
                              }
                          }});
            actions->Add({.id = "asset.new", .label = "New Asset", .menu = EditorMenu::Assets, .order = 1, .invoke = []() {
                              LOG_I(TAG, "New Asset (not implemented)");
                          }});
            actions->Add({.id = "asset.import", .label = "Import...", .menu = EditorMenu::Assets, .order = 2, .invoke = [this, assetCatalog]() {
                              FileBrowserRequest request;
                              request.mode      = FileBrowserMode::OPEN_FILE;
                              request.title     = "Import Asset";
                              request.directory = project.Dir();
                              shell.OpenFileBrowser(request, [assetCatalog](const FileBrowserResult &result) {
                                  if (!result.accepted || assetCatalog == nullptr) {
                                      return;
                                  }
                                  const std::filesystem::path source(result.path);
                                  const std::string           dest = "Project/" + source.filename().string();
                                  AssetMutationService::Get()->Import(result.path, dest, true);
                              });
                          }});
            actions->Add({.id = "asset.cookAll", .label = "Cook All Sources", .menu = EditorMenu::Assets, .order = 3, .invoke = []() {
                              AssetCookService::Get()->RequestCookAll();
                          }});

            // Selection-scoped asset operations. No `menu` => not on the global menu bar; they are
            // invoked by id from the Asset Browser context menu (see AssetBrowserPanel) and gated by
            // the current selection.
            actions->Add({.id      = "asset.open",
                          .label   = "Open",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke =
                              [this, selectedAsset]() {
                                  const sky::Uuid id      = selectedAsset();
                                  auto           *catalog = EditorAssetCatalog::Get();
                                  std::string     type;
                                  if (catalog != nullptr && catalog->GetType(id, type)) {
                                      if (auto *editor = EditorAssetEditorRegistry::Get()->Find(type); editor != nullptr) {
                                          sky::AssetManager::Get()->LoadAsset(id);
                                          editor->Open(id);
                                          return;
                                      }
                                  }
                                  shell.OpenAssetViewer(id);
                              }});
            actions->Add({.id      = "asset.cook",
                          .label   = "Cook",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke =
                              [assetCatalog, selectedAsset]() {
                                  if (assetCatalog != nullptr) {
                                      AssetCookService::Get()->RequestCook(selectedAsset());
                                  }
                              }});
            actions->Add({.id      = "asset.copyReference",
                          .label   = "Copy Reference",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke  = [selectedAsset]() { LOG_I(TAG, "asset reference: %s", selectedAsset().ToString().c_str()); }});
            actions->Add({.id      = "asset.showInExplorer",
                          .label   = "Show in Explorer",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke =
                              [selectedAsset]() {
                                  std::string absolute;
                                  if (auto *db = sky::AssetDataBase::Get(); db != nullptr && db->GetAbsoluteSourcePath(selectedAsset(), absolute)) {
                                      sky::Platform::Get()->RevealInFileExplorer(absolute);
                                  }
                              }});
            actions->Add({.id      = "asset.findReferences",
                          .label   = "Find References",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke  = []() { LOG_I(TAG, "Find References (not implemented)"); }});
            actions->Add({.id = "asset.rename", .label = "Rename", .enabled = selectedWritable, .invoke = [this]() { shell.BeginAssetRename(); }});
            actions->Add({.id = "asset.move", .label = "Move", .enabled = selectedWritable, .invoke = [this]() {
                              shell.BeginAssetRename(); // the inline editor accepts a full path
                          }});
            actions->Add({.id = "asset.duplicate", .label = "Duplicate", .enabled = selectedWritable, .invoke = [assetCatalog, selectedItem]() {
                              const EditorAssetItem item = selectedItem();
                              if (assetCatalog == nullptr || item.path.empty()) {
                                  return;
                              }
                              const auto        dot    = item.path.rfind('.');
                              const auto        slash  = item.path.rfind('/');
                              const bool        hasExt = dot != std::string::npos && (slash == std::string::npos || dot > slash);
                              const std::string base   = hasExt ? item.path.substr(0, dot) : item.path;
                              const std::string ext    = hasExt ? item.path.substr(dot) : std::string{};
                              AssetMutationService::Get()->Duplicate(item.path, base + "_copy" + ext);
                          }});
            actions->Add({.id = "asset.delete", .label = "Delete", .enabled = selectedWritable, .invoke = [selectedAsset]() {
                              if (const auto status = AssetMutationService::Get()->Delete(selectedAsset()); !status)
                                  LOG_E(TAG, "Asset deletion failed: %s", status.Describe().c_str());
                          }});
        }
        actions->Add({.id      = "play.play",
                      .label   = "Play",
                      .icon    = "play",
                      .group   = EditorGroup::Play,
                      .order   = 0,
                      .enabled = [this]() { return playSession.GetState() != PlayState::Playing; },
                      .invoke =
                          [this]() {
                              viewportController->Cancel();
                              if (playSession.Play()) {
                                  LOG_I(TAG, "PIE play");
                              }
                              shell.SetPlayState(playSession.GetState());
                          }});
        actions->Add({.id      = "play.pause",
                      .label   = "Pause",
                      .icon    = "pause",
                      .group   = EditorGroup::Play,
                      .order   = 1,
                      .enabled = [this]() { return playSession.GetState() == PlayState::Playing; },
                      .invoke =
                          [this]() {
                              playSession.Pause();
                              shell.SetPlayState(playSession.GetState());
                          }});
        actions->Add({.id      = "play.stop",
                      .label   = "Stop",
                      .icon    = "stop",
                      .group   = EditorGroup::Play,
                      .order   = 2,
                      .enabled = [this]() { return playSession.GetState() != PlayState::Editing; },
                      .invoke  = [this]() { StopPlay(); }});

        shell.RegisterBuiltinPanelViews();
        RegisterViewportActions();
        panelRegistry.Register({"viewport.controls", "Viewport Controls"});
        shell.SetPanelCommands("viewport.controls", &viewportSettingsCommands);
        shell.RegisterPanelView("viewport.controls", [this]() {
            auto form = std::make_unique<ReflectedFormView>(renderer.GetTextSystem(), "Viewport Controls",
                                                            ReflectedFormContext{viewportSettingsCommands, EditorCore::GetPropertyEditors(),
                                                                                 EditorCore::GetPropertyChanges(), GetDefaultUiTheme()});
            form->Bind({&viewportController->settings, GetTypeNode(TypeInfo<ViewportControlSettings>::RegisteredId())});
            form->SetOnEdited([this]() {
                viewportController->settings.Normalize();
                RefreshViewportSpeedAction();
            });
            return form;
        });
        shell.RegisterPanelView("viewport", [this, texture = renderer.GetSceneTextureId()]() {
            auto image           = std::make_unique<SceneViewport>(viewportController);
            image->extentChanged = [this](Vector2 extent) {
                const uint32_t width  = static_cast<uint32_t>(std::clamp(extent.x, 1.f, 4096.f));
                const uint32_t height = static_cast<uint32_t>(std::clamp(extent.y, 1.f, 4096.f));
                viewportController->SetPickImageExtent(width, height);
                renderer.SetSceneExtent({width, height});
            };
            image->orbitHeld = [this]() { return viewportAlt; };
            image->SetTexture(texture);
            return image;
        });
        shellTarget = MakeShellTarget(&shell);
        shell.Rebuild();

        // Materialize floating windows restored from the saved layout.
        for (const FloatingPanel &fp : layoutModel.GetFloatingPanels()) {
            const uint32_t fw        = fp.width > 1.0f ? static_cast<uint32_t>(fp.width) : 720u;
            const uint32_t fh        = fp.height > 1.0f ? static_cast<uint32_t>(fp.height) : 480u;
            const uint32_t surfaceId = renderer.CreateSurface(fp.panelId, static_cast<int>(fp.x), static_cast<int>(fp.y), fw, fh);
            if (surfaceId != 0) {
                shell.SetSurfaceScale(surfaceId, renderer.SurfaceDpiScale(surfaceId));
                shell.RestoreFloatingPanel(fp.panelId, surfaceId);
            }
        }

        logService.Install();
        LOG_I(TAG, "editor mode: project '%s'", project.name.c_str());
        return true;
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
        if (projectCreation.valid()) {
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
        if (browser == nullptr || projectCreation.valid()) {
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
        if (!result.accepted || hubView == nullptr || projectCreation.valid()) {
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
        if (hubView == nullptr || projectCreation.valid()) {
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
        if (projectCreation.valid()) {
            return;
        }
        projectCreationState   = std::make_shared<ProjectCreationState>();
        projectCreationStarted = std::chrono::steady_clock::now();
        hubView->SetBusy(true);
        hubView->SetStatus("Creating project: starting Python (0s)");
        try {
            // The worker owns the process; UI and registry changes stay on the main thread.
            projectCreation =
                std::async(std::launch::async, [desc = std::move(desc), path = std::move(path), state = projectCreationState, timeout]() {
                    ProjectCreationResult result{path, {}, {}};
                    auto                  process = sky::CreateProcess();
                    if (state->cancel.load()) {
                        result.error = "Project creation cancelled";
                        return result;
                    }
                    if (!process || !process->Start(desc)) {
                        result.error = "Cannot start Python (check SKY_PYTHON and PATH)";
                        return result;
                    }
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
                    return result;
                });
        }
        catch (const std::exception &error) {
            projectCreationState.reset();
            hubView->SetBusy(false);
            hubView->SetStatus(std::string("Cannot start project creation: ") + error.what());
        }
    }

    void SandboxModule::PollProjectCreation()
    {
        if (!projectCreation.valid()) {
            return;
        }
        if (projectCreation.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            const char *stages[] = {"starting Python", "copying game template", "creating platform launchers", "creating asset directories",
                                    "writing project descriptor"};
            const auto  seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - projectCreationStarted).count();
            hubView->SetStatus(std::string("Creating project: ") + stages[projectCreationState->stage.load()] + " (" + std::to_string(seconds) +
                               "s)");
            return;
        }
        ProjectCreationResult result;
        try {
            result = projectCreation.get();
        }
        catch (const std::exception &error) {
            result.error = std::string("Project creation failed: ") + error.what();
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
        if (projectCreation.valid()) {
            projectCreationState->cancel.store(true);
            projectCreation.wait();
            projectCreation = {};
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
        if (browser == nullptr || projectCreation.valid()) {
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

    void SandboxModule::RefreshActorCreationActions()
    {
        auto *creators = EditorActorCreation::Get();
        if (creationRevision == creators->GetRevision())
            return;
        auto *actions = EditorActionRegistry::Get();
        for (const auto &id : creationActions)
            actions->Remove("global", id);
        creationActions.clear();
        for (const auto &[id, creator] : creators->GetTools()) {
            const auto actionId = "scene.create." + id;
            actions->Add({.id      = actionId,
                          .label   = creator->label,
                          .menu    = EditorMenu::Edit,
                          .submenu = "Create",
                          .order   = 20 + creator->order,
                          .enabled =
                              [this, id, identity = std::weak_ptr<const ActorCreation>(creator)]() {
                                  const auto current = identity.lock();
                                  return current && worldDocument && playSession.GetState() == PlayState::Editing &&
                                         current == EditorActorCreation::Get()->Find(id);
                              },
                          .invoke =
                              [this, id, identity = std::weak_ptr<const ActorCreation>(creator)]() {
                                  const auto current = identity.lock();
                                  if (current && current == EditorActorCreation::Get()->Find(id))
                                      worldEditor->Create(id);
                              }});
            creationActions.push_back(actionId);
        }
        creationRevision = creators->GetRevision();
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
            playSession.Tick(delta);
            if (viewportController) {
                viewportController->SetEditing(playSession.GetState() == PlayState::Editing);
                if (!shell.IsPanelInputActive("viewport"))
                    viewportController->Cancel();
                viewportController->Tick(delta);
                if (displayedViewportSpeed != viewportController->settings.speed)
                    RefreshViewportSpeedAction();
                renderer.SetPickContext(viewportController->PickContext());
                const auto &theme = GetDefaultUiTheme();
                renderer.SetSelection(viewportController->SelectedActors(), {theme.colors.selectionOutline, theme.colors.selectionOccluded,
                                                                             theme.metrics.selectionWidth, theme.metrics.selectionMarkerRadius});
                renderer.SetEditorCamera(viewportController->IsEditing() ? std::optional{viewportController->camera} : std::nullopt);
                if (!viewportController->Error().empty() && viewportController->Error() != viewportError) {
                    viewportError = viewportController->Error();
                    LOG_W(TAG, "%s", viewportError.c_str());
                }
            }
            // Reflect document edits (-> title/status dirty marker).
            RefreshDocumentInfo();
        }
        auto *displayWorld = playSession.GetWorld() ? playSession.GetWorld().Get() : worldDocument ? worldDocument->GetWorld() : nullptr;
        EditorWorldContext::Get()->SetWorld(displayWorld, !hubMode && playSession.GetState() == PlayState::Editing);
        renderer.SetWorld(displayWorld);
        renderer.Tick(delta);
        if (viewportController) {
            viewportController->ProcessPicking();
            shell.SetInteractionStatus(viewportController->Error());
        }

        // Coalesced end-of-frame auto-save: only after a committed layout edit.
        if (!hubMode && shell.IsBuilt() && shell.ConsumeLayoutDirty() && !layoutPath.empty()) {
            LayoutPersistence::Save(layoutModel, layoutPath);
        }
    }

    bool SandboxModule::AcceptWindowEvent(sky::WindowID winID)
    {
        if (winID == 0) {
            return true; // id-less event: fall back to the active target
        }
        if (FloatingSurfaceForWindow(winID) != 0) {
            return false;
        }
        if (primaryWindowId == 0) {
            primaryWindowId = winID; // restored floating windows may receive input first
        }
        return winID == primaryWindowId;
    }

    uint32_t SandboxModule::FloatingSurfaceForWindow(sky::WindowID winID) const
    {
        auto *window = winID != 0 ? sky::NativeWindowManager::Get()->GetWindowByID(winID) : nullptr;
        return window != nullptr ? renderer.SurfaceIdForWindow(window) : 0;
    }

    void SandboxModule::RoutePointer(const sky::ui::UIPointerEvent &pointer, sky::WindowID winID)
    {
        if (viewportController)
            viewportController->SetPickSurface(FloatingSurfaceForWindow(winID));
        if (AcceptWindowEvent(winID)) {
            if (hubMode && browser != nullptr && browser->IsOpen()) {
                browser->OnPointerEvent(pointer);
            } else if (auto *target = ActiveTarget()) {
                target->OnPointer(pointer);
            }
        } else {
            RouteFloatingPointer(winID, pointer);
        }
        if (viewportController && !shell.IsPanelInputActive("viewport"))
            viewportController->Cancel();
    }

    bool SandboxModule::RouteFloatingPointer(sky::WindowID winID, const sky::ui::UIPointerEvent &pointer)
    {
        const uint32_t surfaceId = FloatingSurfaceForWindow(winID);
        if (surfaceId == 0) {
            return false;
        }
        shell.DispatchPointerToSurface(surfaceId, pointer);
        return true;
    }

    void SandboxModule::OnMouseButtonDown(const sky::MouseButtonEvent &event)
    {
        viewportAlt = (event.modifiers & static_cast<uint32_t>(KeyMod::ALT)) != 0;
        sky::ui::UIPointerEvent pointer;
        pointer.action    = sky::ui::UIPointerAction::DOWN;
        pointer.button    = static_cast<uint32_t>(event.button);
        pointer.modifiers = event.modifiers;
        pointer.x         = static_cast<float>(event.x);
        pointer.y         = static_cast<float>(event.y);
        RoutePointer(pointer, event.winID);
        if (viewportController)
            viewportController->NavigationKey(0x10, (event.modifiers & static_cast<uint32_t>(KeyMod::SHIFT)) != 0);
        if (!hubMode) {
            // Begin a drag: take OS pointer capture so motion keeps arriving even
            // when the cursor leaves the window (main and floating alike).
            if (auto *window = sky::NativeWindowManager::Get()->GetWindowByID(event.winID)) {
                window->SetPointerCapture(true);
            }
        }
    }

    void SandboxModule::OnMouseButtonUp(const sky::MouseButtonEvent &event)
    {
        sky::ui::UIPointerEvent pointer;
        pointer.action    = sky::ui::UIPointerAction::UP;
        pointer.button    = static_cast<uint32_t>(event.button);
        pointer.modifiers = event.modifiers;
        pointer.x         = static_cast<float>(event.x);
        pointer.y         = static_cast<float>(event.y);
        RoutePointer(pointer, event.winID);
        if (!hubMode) {
            if (auto *window = sky::NativeWindowManager::Get()->GetWindowByID(event.winID)) {
                window->SetPointerCapture(shell.HasPointerCapture(renderer.SurfaceIdForWindow(window)));
            }
        }
    }

    void SandboxModule::OnMouseMotion(const sky::MouseMotionEvent &event)
    {
        sky::ui::UIPointerEvent pointer;
        pointer.action = sky::ui::UIPointerAction::MOVE;
        pointer.x      = static_cast<float>(event.x);
        pointer.y      = static_cast<float>(event.y);
        RoutePointer(pointer, event.winID);

        // Reflect the hovered element's cursor (e.g. a resize cursor on a
        // splitter) on the window under the pointer.
        if (!hubMode) {
            if (auto *window = sky::NativeWindowManager::Get()->GetWindowByID(event.winID)) {
                const uint32_t surfaceId = renderer.SurfaceIdForWindow(window);
                window->SetCursor(shell.DesiredCursor(surfaceId));
            }
        }
    }

    void SandboxModule::OnMouseWheel(const sky::MouseWheelEvent &event)
    {
        if (hubMode) {
            return;
        }
        sky::ui::UIPointerEvent pointer;
        pointer.action     = sky::ui::UIPointerAction::WHEEL;
        pointer.x          = static_cast<float>(event.x);
        pointer.y          = static_cast<float>(event.y);
        pointer.wheelDelta = static_cast<float>(event.delta);
        RoutePointer(pointer, event.winID);
    }

    void SandboxModule::OnMouseLeave(sky::WindowID winID)
    {
        if (hubMode)
            return;
        if (const uint32_t surfaceId = FloatingSurfaceForWindow(winID); surfaceId != 0)
            shell.CancelTooltip(surfaceId);
        else if (AcceptWindowEvent(winID))
            shell.CancelTooltip();
    }

    void SandboxModule::OnKeyDown(const sky::KeyboardEvent &event)
    {
        sky::ui::UIKeyEvent key;
        key.keyCode   = ScanCodeToVirtualKey(event.scanCode);
        key.action    = sky::ui::UIKeyAction::DOWN;
        key.modifiers = static_cast<uint32_t>(event.mod);
        RouteKey(key, event.winID);
    }

    void SandboxModule::OnKeyUp(const sky::KeyboardEvent &event)
    {
        sky::ui::UIKeyEvent key;
        key.keyCode   = ScanCodeToVirtualKey(event.scanCode);
        key.action    = sky::ui::UIKeyAction::UP;
        key.modifiers = static_cast<uint32_t>(event.mod);
        RouteKey(key, event.winID);
    }

    void SandboxModule::RouteKey(const sky::ui::UIKeyEvent &key, sky::WindowID winID)
    {
        viewportAlt = (key.modifiers & static_cast<uint32_t>(KeyMod::ALT)) != 0;
        if (viewportController)
            viewportController->NavigationKey(0x10, (key.modifiers & static_cast<uint32_t>(KeyMod::SHIFT)) != 0);
        if (!AcceptWindowEvent(winID)) {
            if (const uint32_t surfaceId = FloatingSurfaceForWindow(winID); surfaceId != 0) {
                shell.DispatchKeyToSurface(surfaceId, key);
            }
            return;
        }
        if (hubMode && browser != nullptr && browser->IsOpen()) {
            browser->OnKeyEvent(key);
        } else if (auto *target = ActiveTarget()) {
            target->OnKey(key);
        }
    }

    void SandboxModule::OnTextInput(sky::WindowID winID, const char *text)
    {
        if (text == nullptr) {
            return;
        }
        // TranslateMessage emits WM_CHAR control codes for Backspace/Enter/Tab/Esc
        // (0x08/0x0D/0x09/0x1B); drop them so they are not inserted as text.
        sky::ui::UITextInputEvent input;
        for (const char *p = text; *p != '\0'; ++p) {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (c >= 0x20 && c != 0x7F) {
                input.text.push_back(static_cast<char>(c));
            }
        }
        if (input.text.empty()) {
            return;
        }
        if (!AcceptWindowEvent(winID)) {
            if (const uint32_t surfaceId = FloatingSurfaceForWindow(winID); surfaceId != 0) {
                shell.DispatchTextToSurface(surfaceId, input);
            }
            return;
        }
        if (hubMode && browser != nullptr && browser->IsOpen()) {
            browser->OnTextInput(input);
        } else if (auto *target = ActiveTarget()) {
            target->OnText(input);
        }
    }

    void SandboxModule::Shutdown()
    {
        EditorWorldContext::Get()->Clear();
        BindWorldEditor(nullptr);
        renderer.SetInputLostCallback({});
        renderer.SetSurfaceCloseGuard({});
        renderer.SetEditorCamera(std::nullopt);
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
        initialized = false;
    }

} // namespace sky::editor
