//
// Created on 2026/09/21.
//

#pragma once

#include <editor/core/document/DocumentService.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/extension/EditorExtensionHost.h>
#include <editor/core/extension/EditorHostServices.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/preferences/BuiltinPreferencePages.h>
#include <editor/core/preferences/EditorSettings.h>
#include <editor/core/preferences/PreferencePageRegistry.h>
#include <editor/core/preferences/PreferencesPersistence.h>
#include <editor/core/profiler/FrameProfilerModel.h>
#include <editor/core/viewport/ViewportController.h>
#include <editor/core/viewport/ViewportManager.h>
#include <editor/render/EditorRenderer.h>
#include <editor/sandbox/UiTarget.h>
#include <editor/shell/EditorShell.h>
#include <editor/shell/FileBrowserDialog.h>
#include <editor/shell/ProjectManagerView.h>
#include <framework/interface/IModule.h>
#include <framework/platform/Process.h>
#include <framework/project/ExportPreset.h>
#include <framework/project/ProjectDescriptor.h>
#include <framework/project/ProjectLock.h>
#include <framework/window/IWindowEvent.h>
#include <ui/UIContext.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>

namespace sky::editor {
    class WorldEditorState;

    // Editor module: a thin adapter over the engine application/module system.
    //
    // Two modes decided by `--project`:
    //   * no project  -> the Project Manager (hub) view;
    //   * --project X -> the editor shell bound to project X.
    class SandboxModule : public sky::IModule, public sky::IMouseEvent, public sky::IKeyboardEvent {
    public:
        SandboxModule();
        ~SandboxModule() override;

        void RegisterMeta() override;
        bool Init(const sky::StartArguments &args) override;
        void Start() override;
        void Tick(float delta) override;
        void Shutdown() override;
        void SetGizmoVisualProvider(std::shared_ptr<const IGizmoVisualProvider> provider);

        // Platform input (framework broadcasts these); forwarded to the shell/hub.
        void OnMouseButtonDown(const sky::MouseButtonEvent &event) override;
        void OnMouseButtonUp(const sky::MouseButtonEvent &event) override;
        void OnMouseMotion(const sky::MouseMotionEvent &event) override;
        void OnMouseLeave(sky::WindowID winID) override;
        void OnMouseWheel(const sky::MouseWheelEvent &event) override;
        void OnKeyUp(const sky::KeyboardEvent &event) override;
        void OnKeyDown(const sky::KeyboardEvent &event) override;
        void OnTextInput(sky::WindowID winID, const char *text) override;

    private:
        friend class SandboxProjectTestAccess;

        struct ProjectCreationResult {
            std::string path;
            std::string error;
            std::string output;
        };
        struct ProjectCreationState {
            std::atomic_bool      cancel{false};
            std::atomic_bool      finished{false};
            std::atomic_uint      stage{0};
            std::mutex            resultMutex;
            ProjectCreationResult result;
        };
        void StartProjectCreation(sky::ProcessDesc desc, std::string path, std::chrono::milliseconds timeout = std::chrono::seconds(30));
        void PollProjectCreation();
        void CancelProjectCreation();

        bool BuildHub();
        bool BuildEditor(std::string &error);
        void RegisterEditorActions();
        void OpenProject(const std::string &skyprojPath);
        void AddProject();
        void NewProject();
        void NewWorld();
        void ChooseSceneDestination();
        bool CreateScene(const std::string &path, std::string *outError = nullptr);
        void OpenWorld();
        bool OpenWorldPath(const std::string &path, std::string *outError = nullptr);
        void OpenAssetById(const sky::Uuid &id);
        void SaveWorld();
        void SaveActiveLayer();
        void CloseWorld();
        void Quit();
        void PerformQuit();
        void StopPlay();
        enum class SceneActionKind {
            NEW_DIALOG,
            OPEN_DIALOG,
            OPEN,
            OPEN_ASSET,
            CREATE,
            SAVE,
            CLOSE,
            PLAY,
            PAUSE,
            STOP,
            QUIT,
            STRUCTURE,
            PROPERTY_COMMAND,
            STRUCTURE_SETTINGS,
            UNDO,
            REDO,
            CLEAR_HISTORY,
            RELOAD_LAYERS,
            SAVE_ACTIVE_LAYER,
            ADD_SUBLAYER,
            SET_EDIT_LAYER,
            TOGGLE_MUTE_LAYER,
            REMOVE_SUBLAYER,
            SAVE_PREFAB,
            INSTANTIATE_PREFAB,
            END
        };
        struct PendingSceneAction {
            SceneActionKind                    kind;
            std::string                        path, projectDirectory;
            Uuid                               assetId;
            std::shared_ptr<SceneDocument>     document;
            SceneStructureRequest              structure;
            SceneTransformState                target;
            UndoCommandPtr                     command;
            CommandService::CompletionCallback completion;
            CommandService                    *commands         = nullptr;
            uint64_t                           commandRevision  = 0;
            uint64_t                           documentRevision = 0;
        };
        void QueueSceneAction(SceneActionKind kind, std::string path = {}, Uuid assetId = {});
        bool QueueDocumentAction(PendingSceneAction request);
        bool QueueHistory(SceneActionKind kind);
        bool QueuePropertyCommand(UndoCommandPtr command, CommandService::CompletionCallback completion);
        void CancelSceneActions();
        bool QueueStructure(const SceneStructureRequest &request);
        void QueueStructureSettings();
        void OpenStructureSettings(const SceneTransformState &expected);
        void ApplyStructureSettings(SceneStructureOperation operation);
        void DrainSceneActions();
        void ActivateScene(std::shared_ptr<SceneDocument> document, SceneDocumentOpenContext context, std::string type);
        void SceneFailure(std::string message);
        void RegisterViewportActions();
        void RefreshViewportSpeedAction();
        void BindWorldEditor(SceneDocument *document);
        void RefreshDocumentInfo();
        struct ProjectScenePath {
            std::string assetRoot;
            std::string absolute;
            std::string relative;
        };
        bool ResolveProjectScenePath(std::string_view input, ProjectScenePath &out, std::string &outError) const;
        // Directory new/open world dialogs start in (project assets, else user config).
        std::string WorldBasePath() const;
        // Effective UI scale = system DPI scale * the `editor.uiScale` preference.
        float       EffectiveUiScale() const;
        void        OnFileBrowserResult(const FileBrowserResult &result);
        void        CreateProjectFromResult(const FileBrowserResult &result);
        void        AddProjectFromResult(const FileBrowserResult &result);
        bool        RegisterPreferencePages();
        void        LoadPreferences();
        std::string PreferencePath() const;
        void        RemoveFromList(const std::string &skyprojPath);
        void        DeleteProjectFolder(const std::string &skyprojPath);
        void        RefreshHubRecent();
        bool        ValidateProject(const ProjectDescriptor &descriptor, std::string &message);
        void        PaintGui(uint32_t surfaceId, sky::ui::UIPaintContext &context, uint32_t width, uint32_t height);
        void        SaveScreenshot(const sky::aurora::ViewportReadback &pixels);

        // Per-window input routing: records the primary (main) window id on the
        // first non-floating event (or accepts id-less events as a fallback).
        bool     AcceptWindowEvent(sky::WindowID winID);
        uint32_t FloatingSurfaceForWindow(sky::WindowID winID) const;

        // Active UI input sink (hub view or editor shell) for the current mode.
        IUiTarget *ActiveTarget() const
        {
            return (hubMode ? hubTarget : shellTarget).get();
        }

        // Routes a pointer event to the active target (main/hub) or, for a
        // floating window, to that surface.
        void RoutePointer(const sky::ui::UIPointerEvent &pointer, sky::WindowID winID);
        bool RouteFloatingPointer(sky::WindowID winID, const sky::ui::UIPointerEvent &pointer);
        void RouteKey(const sky::ui::UIKeyEvent &key, sky::WindowID winID);

        EditorRenderer renderer;

        // EditorCore services (render-independent) owned by the host.
        PanelRegistry                               panelRegistry;
        LayoutModel                                 layoutModel;
        SelectionService                            selection;
        std::unique_ptr<WorldEditorState>           worldEditor;
        ViewportManager                             viewportManager;
        std::shared_ptr<ViewportController>         viewportController;
        std::shared_ptr<const IGizmoVisualProvider> gizmoVisualProvider;
        CommandService                              viewportSettingsCommands;
        bool                                        viewportAlt            = false;
        float                                       displayedViewportSpeed = 0;
        std::string                                 viewportError;
        LogService                                  logService;
        CommandController                           commandController;
        FrameProfilerModel                          profilerModel;
        std::chrono::steady_clock::time_point       lastFrameCompletedTime;
        bool                                        hasFrameCompletedTime = false;
        EditorExtensionHost                         extensionHost;
        void                                        RefreshActorCreationActions();
        void                                        RefreshLayerActions();
        void                                        RefreshOpinionActions();
        UndoCommandPtr                              MakeOpinionCommand(const Uuid &entity, const Uuid &type, const std::string &member);
        bool                                        CanClearOpinion(const Uuid &entity, const Uuid &type, const std::string &member) const;
        bool ResolveClearOpinion(const Uuid &entity, const Uuid &type, const std::string &member, PropertyDescriptor &property) const;
        std::vector<std::string>     opinionActions;
        std::weak_ptr<SceneDocument> opinionDocument;
        Uuid                         opinionEntity;
        uint64_t                     opinionRevision = ~uint64_t{0};
        std::vector<std::string>     builtinCreators;
        std::vector<std::string>     creationActions;
        std::vector<std::string>     layerActions;
        uint64_t                     creationRevision = ~uint64_t{0};
        std::weak_ptr<SceneDocument> creationDocument;
        CommandService               structureSettingsCommands;
        SceneStructureSettings       structureSettings;
        SceneTransformState          structureSettingsExpected;
        std::weak_ptr<SceneDocument> structureSettingsDocument;

        // Reflected editor settings (one struct per Preferences page); registered with reflection
        // and exposed to the dialog through PreferencePageRegistry.
        GeneralSettings                         generalSettings;
        EditorViewSettings                      editorSettings;
        RenderingSettings                       renderingSettings;
        std::unique_ptr<BuiltinPreferencePages> preferencePages;
        std::shared_ptr<PreferencesPersistence> preferencePersistence;
        std::shared_ptr<PreferencesPersistence> projectPreferencePersistence;
        DocumentService                         sceneDocuments;
        SceneDocumentOpenContext                sceneContext;
        std::string                             sceneType;
        std::shared_ptr<SceneDocument>          worldDocument;
        std::vector<PendingSceneAction>         pendingSceneActions;
        std::string                             sceneStatus;
        std::unique_ptr<sky::ExportPresets>     exportPresets; // project export_presets.json (editor)
        PlaySession                             playSession;
        std::string                             startupWorld;
        bool                                    startupPending  = false;
        bool                                    autoPlayPending = false;
        std::string                             startupAsset;
        struct PendingHostCapture {
            uint32_t                  maxWidth = 1280;
            EditorViewportCaptureDone done;
        };
        struct PendingHostPlayStep {
            float              remainingSeconds = 0.0f;
            float              fixedDt          = 1.0f / 60.0f;
            uint32_t           warmupFrames     = 6u;
            uint32_t           settleFrames     = 4u;
            EditorPlayStepDone done;
        };

        std::string                             screenshotPath;
        std::vector<PendingHostCapture>         pendingHostCaptures;
        std::optional<PendingHostPlayStep>      pendingHostPlayStep;
        uint32_t                                screenshotFrame       = 60;
        uint32_t                                tickCount             = 0;
        uint64_t                                completedRenderFrames = 0;
        std::chrono::steady_clock::time_point   screenshotStarted;
        bool                                    quitAfterScreenshot = false;
        bool                                    quitAfterGpuProfile = false;
        bool                                    screenshotRequested = false;
        bool                                    screenshotTimedOut  = false;
        struct CameraTourWaypoint {
            std::string name;
            Vector3     position{0.f, 0.f, 0.f};
            Vector3     target{0.f, 0.f, 0.f};
            uint32_t    frames = 60;
            std::string screenshot;
        };
        struct CameraTourState {
            bool                            active       = false;
            bool                            finished     = false;
            bool                            quitWhenDone = false;
            bool                            inWarmup     = true;
            bool                            waitingShot  = false;
            uint32_t                        warmupFrames = 45;
            uint32_t                        phaseFrame   = 0;
            size_t                          waypointIdx  = 0;
            uint64_t                        lastRenderFrame = 0;
            std::string                     outDir;
            std::string                     pendingShotPath;
            std::vector<CameraTourWaypoint> waypoints;
            double                          lastStreamingMs    = 0.0;
            double                          lastRendererTickMs = 0.0;
        };
        CameraTourState                         cameraTour;
        bool                                    skipUserLayout = false;
        FrameProfilerSample                     lastProfilerSample;
        bool                                    hasLastProfilerSample = false;
        bool                                    LoadCameraTour(const std::string &path);
        void                                    UpdateCameraTour(sky::World *displayWorld);

        SceneDocument *lastDocPtr      = nullptr; // detects document switches
        bool           lastDocDirty    = false;
        bool           lastDocReadOnly = false;
        std::string    lastDocActiveLayer;
        bool           docInfoApplied  = false; // forces the first title/status push

        // UI-linked shell that composes the panels from the services above.
        EditorShell shell;

        // UI input targets (one active per mode).
        std::unique_ptr<IUiTarget> hubTarget;
        std::unique_ptr<IUiTarget> shellTarget;

        // Hub (project manager) mode.
        bool                                  hubMode             = false;
        bool                                  quitAfterAssetClose = false;
        std::unique_ptr<sky::ui::UIContext>   hubContext;
        ProjectManagerView                   *hubView = nullptr;
        FileBrowserDialog                    *browser = nullptr;
        ProjectDescriptor                     project;
        sky::ProjectLock                      projectLock;
        std::thread                           projectCreationThread;
        std::shared_ptr<ProjectCreationState> projectCreationState;
        std::chrono::steady_clock::time_point projectCreationStarted;

        sky::EventBinder<sky::IMouseEvent>    mouseBinder;
        sky::EventBinder<sky::IKeyboardEvent> keyBinder;

        bool          initialized   = false;
        float         systemUiScale = 1.0f;     // DPI scale (dpi/96); SKY_UI_SCALE overrides
        float         uiScale       = 1.0f;     // effective = systemUiScale * editor.uiScale
        std::string   layoutPath;               // per-user editor layout file (empty if unavailable)
        std::string   rhiName         = "Auto"; // active RHI name for the status bar
        sky::WindowID primaryWindowId = 0;      // main window id, learned from the first event
    };

} // namespace sky::editor
