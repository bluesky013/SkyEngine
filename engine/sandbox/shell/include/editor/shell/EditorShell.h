//
// Created on 2026/09/22.
//

#pragma once

#include <editor/core/command/CommandService.h>
#include <editor/core/console/CommandController.h>
#include <editor/core/filebrowser/FileBrowserTypes.h>
#include <editor/core/layout/DockInteraction.h>
#include <editor/core/layout/LayoutModel.h>
#include <editor/core/layout/PanelRegistry.h>
#include <editor/core/log/LogService.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/profiler/FrameProfilerModel.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyModel.h>
#include <editor/core/selection/SelectionService.h>
#include <editor/shell/PreferencesDialog.h>
#include <editor/widgets/TooltipHost.h>
#include <framework/window/Cursor.h>
#include <ui/UIDrawData.h>
#include <ui/UIEvent.h>
#include <ui/UIRect.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky::ui {
    class UIElement;
    class UIContext;
    class UIPaintContext;
    class UIEventRouter;
    class UITextSystem;
} // namespace sky::ui

namespace sky {
    struct ExportPresets;
} // namespace sky

namespace sky::editor {

    class FileBrowserDialog;
    class PreferencesDialog;
    class PreferencePageRegistry;
    class PreferencesPersistence;
    class SceneDocument;
    class INewWorldDialog;
    class EditorAssetCatalog;
    class AssetBrowserPanel;
    class AssetViewerWidget;

    // UI-linked editor shell.
    //
    // Composes a `sky::ui` element tree from the render-independent layout model
    // and panel registry, hosts the built-in panel views, and paints them. It
    // owns no render/RHI state; the editor renderer just draws the produced draw
    // data.
    class EditorShell {
    public:
        using PanelViewFactory = std::function<std::unique_ptr<sky::ui::UIElement>()>;

        EditorShell();
        ~EditorShell();

        EditorShell(const EditorShell &)            = delete;
        EditorShell &operator=(const EditorShell &) = delete;

        // Services the shell reads from (owned by the editor host).
        void SetTextSystem(sky::ui::UITextSystem *text);
        void SetLayout(LayoutModel *layout);
        void SetPanelRegistry(PanelRegistry *registry);
        void SetSelection(SelectionService *selection);
        void SetLogService(LogService *log);
        void SetCommandController(CommandController *console);
        void SetProfilerModel(FrameProfilerModel *model);
        // Optional: the object the Inspector renders. Null shows an empty state.
        void SetInspectorModel(PropertyModel *model);

        // Asset browser: the catalog it reads, plus handlers for invoking a registered asset
        // action by id and for opening an asset (product-load path).
        void SetAssetCatalog(EditorAssetCatalog *catalog);
        void SetAssetActionHandler(std::function<bool(const std::string &)> handler);
        void SetAssetOpenHandler(std::function<void(const Uuid &)> handler);
        void SetAssetRenameHandler(std::function<void(const std::string &, const std::string &)> handler);
        // Begin an inline rename/move edit on the asset browser (if attached).
        void BeginAssetRename();

        // Optional: resolves the current selection to reflected data for the inspector.
        void SetPropertySource(IEditorPropertySource *source);

        // Opens the reusable file browser as a modal over the shell. The callback
        // receives the result on accept/cancel. While open, the dialog captures
        // pointer/keyboard/text input.
        void OpenFileBrowser(const FileBrowserRequest &request, std::function<void(const FileBrowserResult &)> callback);
        bool IsFileBrowserOpen() const
        {
            return browserOpen;
        }

        // Opens the reusable asset viewer widget (header + reserved preview + reflected cook settings) as a
        // modal overlay for the given asset.
        void OpenAssetViewer(const Uuid &asset);
        void TickAssetViews(float delta);
        void TickTooltips(float delta);
        void CancelTooltip(uint32_t surfaceId = 0);
        bool IsAssetViewerOpen() const;
        void RequestCloseAssetViews();
        bool AreAssetViewsClosing() const;
        void SetAssetToolHost(std::function<uint32_t(const std::string &)> create, std::function<void(uint32_t)> retire);
        bool RequestCloseAssetTool(uint32_t surfaceId);

        // Registers the asset-viewer-scoped actions (File/Edit) that drive the viewer's chrome
        // while its "assetViewer" scope is active. Idempotent; called lazily when the viewer opens.
        // See docs/editor/ui-layout-and-chrome-plan.md (P7).
        void RegisterAssetViewerActions();

        // Preferences: the shell hosts one dialog over the registered reflected settings pages.
        // `onApplied` is invoked after a commit so the host can persist.
        void SetPreferences(PreferencePageRegistry *registry, std::function<void()> onApplied);
        void SetPreferencesPersistence(std::shared_ptr<PreferencesPersistence> persistence);
        void OpenPreferences();
        void OpenProjectSettings(PreferencePageRegistry                 *registry,
                                 std::shared_ptr<PreferencesPersistence> persistence,
                                 std::function<void()>                   onApplied = {});
        bool IsPreferencesOpen() const;

        // Project-level world configuration. The shell hosts the dialog over the
        // supplied world document.
        // Repeating the same pointer also notifies in-place document reloads.
        void SetWorldDocument(SceneDocument *document);

        // Project export presets (`export_presets.json`), edited by the reflected
        // "Export Presets" panel; `path` is where edits are persisted.
        void SetExportPresets(sky::ExportPresets *presets, std::string path);

        // Actions: the toolbar, menus, and keyboard shortcuts all drive
        // EditorActionRegistry entries by id (there are no per-command handlers).
        // Returns true when the id resolved (invoked or disabled-and-consumed).
        bool InvokeAction(const std::string &id);
        // Refreshes menu/toolbar state in place; rebuilds entries only when scope/registration changes.
        void RefreshActions();

        // Icon registry (name -> UI texture), used to draw toolbar action icons.
        void SetIcon(const std::string &name, sky::ui::UITextureId texture);

        // Restores the default layout (View > Reset Layout).
        void ResetLayout();

        // Opens the "New World" create dialog. The callback receives the full
        // world file path.
        void OpenNewWorldDialog(const std::string &location, const std::string &name, std::function<void(const std::string &)> onCreate);

        // Main-window device DPI. User zoom is applied independently to every
        // surface, including windows whose device DPI differs from the main one.
        void  SetUiScale(float scale);
        void  SetUserUiScale(float scale);
        float GetSurfaceUiScale(uint32_t surfaceId = 0) const;

        // Status-bar values resolved by the host (project/engine/RHI/mode/fps).
        void SetStatusInfo(const std::string &project, const std::string &rhi, const std::string &mode);
        void SetFrameStats(float fps);
        void SetStreamingStatus(const std::string &status) { statusTextureStreaming = status; }
        void SetInteractionStatus(std::string message)
        {
            interactionStatus = std::move(message);
        }

        // The open document's display name + dirty flag; shown in the status bar
        // and pushed to `titleHandler` (the host applies it to the OS window
        // title). Empty name -> "Untitled".
        void SetDocumentInfo(const std::string &name, bool dirty);
        void SetTitleHandler(std::function<void(const std::string &)> handler)
        {
            titleHandler = std::move(handler);
        }

        // Play state is reported by the host so the toolbar/status reflect it and
        // F5 can toggle Play/Pause. The commands themselves are actions.
        void      SetPlayState(PlayState state);
        PlayState GetPlayState() const
        {
            return playState;
        }

        // Registers a view factory for a panel id. Falls back to a titled frame
        // when no factory is registered.
        void RegisterPanelView(const std::string &panelId, PanelViewFactory factory);

        // Registers the built-in panel views for the default panel ids.
        void RegisterBuiltinPanelViews();

        // (Re)builds the element tree from the current layout + registry. Panel
        // views are preserved across rebuilds through the view registry.
        void Rebuild();
        bool IsBuilt() const
        {
            return built;
        }

        // Sets the surface size and re-applies panel rectangles.
        void Layout(float width, float height);
        void Paint(sky::ui::UIPaintContext &context);

        // Input entry points (device pixels). The host maps platform events to
        // these and forwards them; the shell dispatches through the UI event
        // router. Returns whether the event was handled.
        bool                DispatchPointer(const sky::ui::UIPointerEvent &event);
        bool                DispatchKey(const sky::ui::UIKeyEvent &event);
        bool                DispatchText(const sky::ui::UITextInputEvent &event);
        sky::ui::UIElement *HitTest(float x, float y) const;

        // Whether the UI wants input (used to gate viewport input).
        bool            WantsInput() const;
        bool            IsPanelInputActive(const std::string &panelId) const;
        void            ResetInput();
        bool            HasPointerCapture(uint32_t surfaceId = 0) const;
        void            SetPanelCommands(const std::string &panelId, CommandService *commands);
        CommandService &ActiveCommands() const;

        size_t GetPanelCount() const
        {
            return attachedViews.size();
        }
        bool HasPanel(const std::string &panelId) const;
        // Toggles a panel's visibility through the layout model and rebuilds.
        void SetPanelVisible(const std::string &panelId, bool visible);

        // View registry: returns the view for a panel, creating it if needed.
        // The returned view may be detached (floating/hidden).
        sky::ui::UIElement *GetPanelView(const std::string &panelId);
        // Detaches a panel view and transfers ownership (used when moving a panel
        // into a floating window's UI context).
        std::unique_ptr<sky::ui::UIElement> TakePanelView(const std::string &panelId);
        bool                                IsPanelAttached(const std::string &panelId) const;

        // True once since the last call if the layout was mutated by a committed
        // edit (dock/close/float/ratio/reset). The host auto-saves on this.
        bool ConsumeLayoutDirty();

        // Floating surfaces: a panel rendered in its own window's UI context
        // (surfaceId 0 is the main window). Paint/input are dispatched per surface.
        uint32_t FloatPanelToSurface(const std::string &panelId, uint32_t surfaceId, const FloatingPanel &geometry);
        // Binds a panel that is already in the model's floating set (startup
        // restore) to a surface, without re-floating it.
        uint32_t RestoreFloatingPanel(const std::string &panelId, uint32_t surfaceId);
        void     DockFloatingPanel(const std::string &panelId, const std::string &targetPanelId, DockPosition position);
        void     SetFloatingGeometry(const std::string &panelId, float x, float y, float width, float height);
        void     PaintSurface(uint32_t surfaceId, sky::ui::UIPaintContext &context, float width, float height);
        bool     DispatchPointerToSurface(uint32_t surfaceId, const sky::ui::UIPointerEvent &event);
        bool     DispatchKeyToSurface(uint32_t surfaceId, const sky::ui::UIKeyEvent &event);
        bool     DispatchTextToSurface(uint32_t surfaceId, const sky::ui::UITextInputEvent &event);
        bool     IsPanelFloating(const std::string &panelId) const;
        uint32_t GetPanelSurface(const std::string &panelId) const;

        // Cursor the OS should show for a surface (0 = main), based on what is
        // hovered (e.g. a resize cursor over a splitter).
        sky::StandardCursor DesiredCursor(uint32_t surfaceId = 0) const;

        // Per-window DPI scale for a floating surface (its UI is themed/scaled
        // independently from the main window).
        void SetSurfaceScale(uint32_t surfaceId, float scale);
        // True once if a tab was torn out (dragged outside the dock area); the
        // host creates the surface and calls FloatPanelToSurface. Outputs the id.
        bool ConsumeFloatRequest(std::string &panelId);

    private:
        void OpenSettings(PreferencePageRegistry                 *registry,
                          std::shared_ptr<PreferencesPersistence> persistence,
                          std::string                             title,
                          std::function<void()>                   onApplied);
        // Topmost open modal dialog (preferences over file browser); nullptr if
        // none. Used to route input while a modal is open.
        sky::ui::UIElement     *ActiveModal() const;
        sky::ui::UIElement     *TooltipRoot(uint32_t surfaceId) const;
        TooltipInteractionScope TooltipScope(uint32_t surfaceId) const;

        // Texture for a registered icon name (UI_INVALID_TEXTURE if unknown).
        sky::ui::UITextureId ResolveIcon(const std::string &name) const;

        // One layout tab: an optional header row plus the active panel's body.
        struct Slot {
            sky::ui::UIElement      *header = nullptr;
            sky::ui::UIElement      *body   = nullptr;
            sky::ui::UIRect          rect;        // tab area (header + body)
            std::string              activePanel; // panel currently shown
            std::vector<std::string> panels;      // filtered panel ids in tab order
        };

        // One floating window's UI: its own context + router + the panel view.
        struct Surface {
            TooltipHost                             tooltip;
            std::shared_ptr<void>                   actionLifetime;
            std::unique_ptr<sky::ui::UIContext>     context;
            std::unique_ptr<sky::ui::UIEventRouter> router;
            std::string                             panelId;
            sky::ui::UIElement                     *view          = nullptr;
            uint64_t                                themeRevision = 0;
            AssetViewerWidget                      *assetTool     = nullptr;
            Uuid                                    asset;
            std::string                             actionScope;
        };
        void OpenPendingAssetTools();
        void RegisterAssetViewerActions(AssetViewerWidget *viewer, const std::string &scope, std::weak_ptr<void> lifetime);
        std::function<uint32_t(const std::string &)> createAssetTool;
        std::function<void(uint32_t)>                retireAssetTool;
        std::vector<Uuid>                            pendingAssetTools;

        // Event router for a floating surface (>0). Null if unknown; surface 0
        // uses the main router through the public Dispatch* methods.
        sky::ui::UIEventRouter *SurfaceRouter(uint32_t surfaceId);
        bool                    PrepareSurfaceInput(uint32_t surfaceId);
        void                    UpdateCommandContext(uint32_t surfaceId);
        // Creates a surface's UI context + router and moves the panel view into
        // it. Shared by float (tear-out) and startup restore.
        uint32_t CreateSurfaceContext(const std::string &panelId, uint32_t surfaceId);

        void                                ApplyTheme(sky::ui::UIContext *target = nullptr);
        void                                CreateNode(LayoutNode *node, const sky::ui::UIRect &rect);
        void                                ApplyNode(LayoutNode *node, const sky::ui::UIRect &rect, size_t &panelCursor);
        sky::ui::UIElement                 *CreatePanelView(const std::string &panelId);
        std::unique_ptr<sky::ui::UIElement> MakePanelView(const std::string &panelId);
        sky::ui::UIElement                 *AdoptView(const std::string &panelId, std::unique_ptr<sky::ui::UIElement> element);
        void                                HarvestViews();
        std::vector<std::string>            VisiblePanelIds() const;

        // Splitter + tab-drag interaction.
        void CreateSplitters(const sky::ui::UIRect &contentRect);
        void UpdateSplitters(const sky::ui::UIRect &contentRect);
        void BeginTabPress(const std::string &panelId, float x, float y);
        void TabDragMove(float x, float y);
        void TabDragEnd(float x, float y);
        void UpdateDropHighlight(float x, float y);
        void ApplyTabDrop(float x, float y);
        int  FindSlotAt(float x, float y) const;

        std::unique_ptr<sky::ui::UIContext>                   context;
        std::unique_ptr<sky::ui::UIEventRouter>               eventRouter;
        TooltipHost                                           tooltip;
        LayoutModel                                          *layoutModel   = nullptr;
        PanelRegistry                                        *panelRegistry = nullptr;
        sky::ui::UITextSystem                                *textSystem    = nullptr;
        std::unordered_map<std::string, sky::ui::UITextureId> icons;
        SelectionService                                     *selection         = nullptr;
        LogService                                           *logService        = nullptr;
        CommandController                                    *commandController = nullptr;
        FrameProfilerModel                                   *profilerModel     = nullptr;
        PropertyModel                                        *inspectorModel    = nullptr;
        IEditorPropertySource                                *propertySource    = nullptr;
        float                                                 uiScale           = 1.0f;
        float                                                 deviceUiScale     = 1.0f;
        float                                                 userUiScale       = 1.0f;

        EditorAssetCatalog                                           *assetCatalog = nullptr;
        AssetBrowserPanel                                            *assetPanel   = nullptr;
        std::function<bool(const std::string &)>                      assetActionHandler;
        std::function<void(const Uuid &)>                             assetOpenHandler;
        std::function<void(const std::string &, const std::string &)> assetRenameHandler;

        std::unordered_map<std::string, PanelViewFactory> viewFactories;
        // View registry: views not currently attached to the main context. Views
        // attached to the main context are owned by it; this pool holds the rest
        // (floating/hidden) so identity survives Rebuild.
        std::unordered_map<std::string, std::unique_ptr<sky::ui::UIElement>> detachedViews;
        std::unordered_map<std::string, sky::ui::UIElement *>                attachedViews;

        std::unordered_map<uint32_t, Surface>             surfaces;        // surfaceId -> floating UI
        std::unordered_map<std::string, uint32_t>         panelSurfaceIds; // panelId -> surfaceId
        std::unordered_map<uint32_t, float>               surfaceScales;   // surfaceId -> DPI scale
        uint32_t                                          activeInputSurface = 0;
        std::string                                       activeCommandPanel;
        std::unordered_map<std::string, CommandService *> panelCommands;
        uint64_t                                          mainThemeRevision = 0;

        std::vector<Slot>                              slots; // per-tab, matching tree traversal order
        std::vector<sky::ui::UIElement *>              splitterHandles;
        std::vector<SplitterBand>                      splitterBands;
        sky::ui::UIElement                            *dropHighlight = nullptr;
        sky::ui::UIElement                            *dragGhost     = nullptr;
        std::string                                    dragPanel;
        std::string                                    dragGhostText;
        std::string                                    pendingFloatPanel;
        bool                                           dragActive         = false;
        float                                          dragStartX         = 0.0f;
        float                                          dragStartY         = 0.0f;
        sky::ui::UIElement                            *menuBarElement     = nullptr;
        sky::ui::UIElement                            *toolBarElement     = nullptr;
        sky::ui::UIElement                            *statusBarElement   = nullptr;
        FileBrowserDialog                             *fileBrowserElement = nullptr;
        std::function<void(const FileBrowserResult &)> browserCallback;
        FileBrowserRequest                             browserRequest;
        bool                                           browserOpen = false;

        // Registry actions/snapshots may outlive their creating shell. Only the
        // shell owns this signal; callbacks hold weak references and become inert
        // at the start of destruction without removing another shell's actions.
        std::shared_ptr<void> actionLifetime       = std::make_shared<int>(0);
        uint64_t              actionChromeRevision = 0;
        uint64_t              chromeGeneration     = 0;
        std::string           actionChromeScope;
        bool                  refreshingActions = false;
        bool                  actionIconsDirty  = true;

        AssetViewerWidget *assetViewerElement = nullptr;
        Uuid               assetViewerAsset;
        bool               assetViewerOpen  = false;
        bool               assetViewerScope = false; // scope stack holds "assetViewer"

        PreferencesDialog                      *preferencesElement = nullptr;
        PreferencePageRegistry                 *preferenceRegistry = nullptr;
        std::function<void()>                   preferencesApplied;
        std::shared_ptr<PreferencesPersistence> preferencesPersistence;
        SettingsTarget                          openedSettings;
        bool                                    preferencesOpen = false;

        SceneDocument                           *worldDocument   = nullptr;
        PlayState                                playState       = PlayState::Editing;
        INewWorldDialog                         *newWorldElement = nullptr;
        bool                                     newWorldOpen    = false;
        std::string                              newWorldLocation;
        std::string                              newWorldName;
        std::function<void(const std::string &)> newWorldCreate;
        float                                    width        = 1280.0f;
        float                                    height       = 720.0f;
        float                                    headerHeight = 32.0f;
        float                                    footerHeight = 22.0f;

        sky::ExportPresets *exportPresets = nullptr;
        std::string         exportPresetsPath;

        std::string interactionStatus;
        std::string statusProject = "SkyEngine";
        std::string statusRhi     = "-";
        std::string statusMode    = "Edit";
        float       statusFps     = 0.0f;
        std::string statusTextureStreaming;

        std::string                              documentName;
        bool                                     documentDirty = false;
        std::function<void(const std::string &)> titleHandler;

        bool built          = false;
        bool pendingRebuild = false;
        bool layoutDirty    = false;
    };

} // namespace sky::editor
