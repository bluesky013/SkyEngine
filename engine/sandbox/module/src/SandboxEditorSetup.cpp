//
// Created on 2026/12/06.
//

#include <editor/sandbox/SandboxModule.h>

#include <content/editor/WorldEditorState.h>
#include <algorithm>
#include <cctype>
#include <core/file/FileSystem.h>
#include <core/file/FileUtil.h>
#include <core/logger/Logger.h>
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
#include <editor/core/resource/SandboxResources.h>
#include <editor/sandbox/UiIconBuilder.h>
#include <editor/shell/SceneViewport.h>
#include <editor/ui/EditorPanelProvider.h>
#include <editor/ui/UiTheme.h>
#include <editor/widgets/ReflectedFormView.h>
#include <filesystem>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <editor/core/resource/UiIconCache.h>
#include <framework/platform/PlatformBase.h>
#include <framework/window/NativeWindowManager.h>
#include <framework/world/ComponentFactory.h>
#include <fstream>
#include <iterator>
#include <nanosvg/nanosvg.h>
#include <nanosvg/nanosvgrast.h>
#include <ui/IUITextureRegistry.h>
#include <ui/UILayout.h>
#include <ui/widgets/Image.h>

namespace {
    constexpr const char *TAG = "SandboxModule";
}

namespace sky::editor {

    namespace {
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
    } // namespace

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
        // Source paths stay relative to each mount's assets root.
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

        // Clear before draining extensions so their registered actions survive host setup.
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

        // Extension icons share the built-in icon namespace, keyed by file stem.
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
        worldEditor = std::make_unique<WorldEditorState>(selection, &extensionHost);
        worldEditor->SetStructureDispatcher([this](const SceneStructureRequest &request) { return QueueStructure(request); });
        EditorCore::GetCommandService().SetHistoryDispatcher(
            [this](bool redo) { return QueueHistory(redo ? SceneActionKind::REDO : SceneActionKind::UNDO); });
        EditorCore::GetCommandService().SetExecutionDispatcher([this](UndoCommandPtr command, CommandService::CompletionCallback completion) {
            return QueuePropertyCommand(std::move(command), std::move(completion));
        });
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
        shell.SetAssetOpenHandler([this](const sky::Uuid &id) { QueueSceneAction(SceneActionKind::OPEN_ASSET, {}, id); });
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

        UiIconCache::Get()->SetRoot(SandboxResources::CacheRoot());
        InstallUiIconBuilder();
        shell.SetLogService(&logService);
        shell.SetCommandController(&commandController);
        profilerModel.SetGpuProfilingToggle(
            [this]() { return renderer.IsGpuProfilingEnabled(); },
            [this](bool enabled) { return renderer.SetGpuProfilingEnabled(enabled); });
        profilerModel.SetAliasingModeToggle(
            [this]() {
                return renderer.GetTransientAliasingMode() == sky::aurora::TransientAliasingMode::HEAP ? FrameAliasingMode::HEAP
                                                                                                       : FrameAliasingMode::OBJECT;
            },
            [this](FrameAliasingMode mode) {
                const auto mapped = mode == FrameAliasingMode::HEAP ? sky::aurora::TransientAliasingMode::HEAP
                                                                    : sky::aurora::TransientAliasingMode::OBJECT;
                return renderer.SetTransientAliasingMode(mapped);
            });
        shell.SetProfilerModel(&profilerModel);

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

        RegisterEditorActions();

        shell.RegisterBuiltinPanelViews();
        RegisterViewportActions();
        panelRegistry.Register({"scene.structure", "Object Structure"});
        shell.SetPanelCommands("scene.structure", &structureSettingsCommands);
        shell.RegisterPanelView("scene.structure", [this]() {
            auto form = std::make_unique<ReflectedFormView>(renderer.GetTextSystem(), "Object Structure",
                                                            ReflectedFormContext{structureSettingsCommands, EditorCore::GetPropertyEditors(),
                                                                                 EditorCore::GetPropertyChanges(), GetDefaultUiTheme()});
            form->Bind({&structureSettings, GetTypeNode(TypeInfo<SceneStructureSettings>::RegisteredId())});
            return form;
        });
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
        viewportManager.DestroyAll();
        viewportManager.Create(ViewportPresets::EditorViewport("viewport"));
        shell.RegisterPanelView("viewport", [this, texture = renderer.GetSceneTextureId()]() {
            auto image           = std::make_unique<SceneViewport>(viewportController);
            image->extentChanged = [this](Vector2 extent) {
                const uint32_t width  = static_cast<uint32_t>(std::clamp(extent.x, 1.f, 4096.f));
                const uint32_t height = static_cast<uint32_t>(std::clamp(extent.y, 1.f, 4096.f));
                viewportManager.SetSize("viewport", width, height);
                viewportController->SetPickImageExtent(width, height);
                renderer.SetSceneExtent({width, height});
            };
            image->orbitHeld = [this]() { return viewportAlt; };
            image->SetProfilerModel(&profilerModel);
            image->SetTextSystem(renderer.GetTextSystem());
            image->SetTexture(texture);
            return image;
        });
        auto registerExternalPanel = [this](IEditorPanelProvider *provider) {
            if (!provider)
                return;
            const std::string id       = provider->GetId();
            const std::string title    = provider->GetTitle();
            const std::string actionId = provider->GetMenuActionId();
            if (id.empty())
                return;
            panelRegistry.Register({id, title});
            if (CommandService *panelCmds = provider->GetCommands())
                shell.SetPanelCommands(id, panelCmds);
            shell.RegisterPanelView(id, [this, id]() -> std::unique_ptr<sky::ui::UIElement> {
                if (auto *live = EditorPanelProviderRegistry::Get()->Find(id))
                    return live->CreateView(renderer.GetTextSystem());
                return nullptr;
            });
            if (!actionId.empty()) {
                EditorActionRegistry::Get()->Add({.id     = actionId,
                                                  .label  = title,
                                                  .menu   = EditorMenu::View,
                                                  .order  = provider->GetMenuOrder(),
                                                  .invoke = [this, id]() { shell.SetPanelVisible(id, true); }});
                if (std::find(externalPanelActions.begin(), externalPanelActions.end(), actionId) == externalPanelActions.end())
                    externalPanelActions.push_back(actionId);
            }
        };
        auto unregisterExternalPanel = [this](const std::string &id, const std::string &actionId) {
            shell.SetPanelVisible(id, false);
            shell.RegisterPanelView(id, {});
            shell.SetPanelCommands(id, nullptr);
            panelRegistry.Unregister(id);
            if (!actionId.empty()) {
                EditorActionRegistry::Get()->Remove("global", actionId);
                std::erase(externalPanelActions, actionId);
            }
        };
        for (IEditorPanelProvider *provider : EditorPanelProviderRegistry::Get()->Entries())
            registerExternalPanel(provider);
        EditorPanelProviderRegistry::Get()->SetHostObserver(std::move(registerExternalPanel), std::move(unregisterExternalPanel));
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

        EditorHostServices hostServices;
        hostServices.playSession     = &playSession;
        hostServices.logService      = &logService;
        hostServices.profilerModel   = &profilerModel;
        hostServices.viewportManager = &viewportManager;
        hostServices.cameraResolver = [this](std::string_view) -> EditorCamera * {
            return viewportController ? &viewportController->camera : nullptr;
        };
        hostServices.saveWorld = [this](std::string &outError) -> bool {
            if (!worldDocument) {
                outError = "no active scene document";
                return false;
            }
            if (!worldDocument->Save()) {
                outError = worldDocument->GetLastError();
                return false;
            }
            RefreshDocumentInfo();
            return true;
        };
        hostServices.openWorld = [this](std::string_view path, std::string &outError) -> bool {
            ProjectScenePath resolved;
            if (!ResolveProjectScenePath(path, resolved, outError)) {
                return false;
            }
            return OpenWorldPath(resolved.absolute, &outError);
        };
        hostServices.createWorld = [this](std::string_view path, std::string &outError) -> bool {
            ProjectScenePath resolved;
            if (!ResolveProjectScenePath(path, resolved, outError)) {
                return false;
            }
            return CreateScene(resolved.absolute, &outError);
        };
        hostServices.captureViewport = [this](std::string_view, uint32_t maxWidth, EditorViewportCaptureDone done) -> bool {
            if (!initialized || !done) {
                return false;
            }
            pendingHostCaptures.push_back(PendingHostCapture{maxWidth, std::move(done)});
            renderer.RequestSceneReadback();
            return true;
        };
        hostServices.stepPlaySession = [this](float seconds, float fixedDt, EditorPlayStepDone done) -> bool {
            if (!initialized || !done || pendingHostPlayStep.has_value()) {
                return false;
            }
            if (!std::isfinite(seconds) || seconds <= 0.0f || seconds > PlaySession::kMaxStepSeconds || !std::isfinite(fixedDt) ||
                fixedDt < PlaySession::kMinStepFixedDt || fixedDt > PlaySession::kMaxStepFixedDt ||
                seconds > fixedDt * static_cast<float>(PlaySession::kMaxStepIterations) + 1e-4f) {
                return false;
            }
            const bool startingFresh = playSession.GetState() == PlayState::Editing;
            if (startingFresh && !playSession.Play()) {
                return false;
            }
            if (playSession.GetState() == PlayState::Playing) {
                playSession.Pause();
            }
            shell.SetPlayState(playSession.GetState());
            pendingHostPlayStep = PendingHostPlayStep{seconds, fixedDt, startingFresh ? 6u : 2u, 4u, std::move(done)};
            return true;
        };
        hostServices.getSceneDocument = [this]() -> SceneDocument * {
            return worldDocument.get();
        };
        hostServices.beforeSceneEdit = [this]() {
            if (viewportController) {
                viewportController->Cancel();
            }
        };
        hostServices.afterSceneEdit = [this](bool rebuildBindings) {
            if (rebuildBindings && worldDocument) {
                BindWorldEditor(worldDocument.get());
            }
            RefreshLayerActions();
            RefreshOpinionActions();
            RefreshDocumentInfo();
        };
        EditorHostServiceRegistry::Get()->BindServices(std::move(hostServices));
        EditorHostServiceRegistry::Get()->SetProjectRoot(project.Dir());

        LOG_I(TAG, "editor mode: project '%s'", project.name.c_str());
        return true;
    }

} // namespace sky::editor
