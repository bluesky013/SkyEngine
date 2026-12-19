# editor Specification

## Purpose

Define SkyEngine's native non-Qt Sandbox Editor architecture across `EditorCore`, `EditorUi`, `EditorWidgets`, `EditorShell`, `EditorRender`, `SandboxModule`, and `SandboxEditor`: project hub and creation defaults, native `LayeredSceneDocument` authoring and isolated deterministic Play-In-Editor (`PlaySession`), unified `EditorActionRegistry`/`UiTheme`/`UiSkin` chrome and docking, generic `ReflectedFormView`/`ReflectedInspectorPanel`, off-thread asset catalog/cooking and extensible asset viewers/editors, and Aurora-backed viewport rendering, picking, selection silhouettes, transform gizmos, camera navigation, and live FrameGraph profiling.

## Requirements

### Requirement: Modular EditorCore, Project Hub, Creation Defaults & Deterministic PIE

`SandboxEditor` (`engine/sandbox/app`) SHALL run a native non-Qt window/event loop (`Framework` `Platform` + `NativeWindow`) over strictly layered targets: UI/render/Aurora-free `EditorCore` (`Core` + `Framework` only), low-level `EditorUi` (`Core` + `UI` seam), reusable `EditorWidgets` (`UiSkin`, `ReflectedFormView`, `ActionBarBuilder`, `ToolBar`, `MenuBar`, `StatusBar`, `TooltipHost` — no `EditorShell`), `EditorShell`, single-device `EditorRender`, and `SandboxModule`. Process-shared services (`CommandService` with transactions, mutation revisions, pre-traversal preparation hooks, and incarnation/session guards; `SelectionService`; `EditorAssetCatalog`; `PropertyEditorRegistry`; `PropertyChangeNotifier`; `EditorActionRegistry`; `EditorHostServiceRegistry`/`EditorHostServices`) SHALL use `sky::Singleton` storage across DLLs without engine-to-plugin dependencies. Launching without `--project` SHALL open the Project Manager Hub (exception-free background project creation with `<name>.skyproj`, `source/` game-module scaffold, `assets/`/`configs/`/`cache/`, engine-version validation, `<project>/cache/editor.lock` single-instance hard lock, workspace-shadows-engine mounting, and project-shared creation defaults in `configs/editor.json` referencing repository `shapes/cube.glb`, `shapes/ground_plane.glb`, `materials/lit.mat` separately from user preferences). `PlaySession` SHALL duplicate the edit `World` + subsystems for isolated `Play`/`Pause`/`Stop` and bounded deterministic `Step(seconds, fixedDt)` (entering Play if Editing, advancing fixed sub-steps, leaving `Paused`, exposed via `EditorHostServices::stepPlaySession`), and `EditorRenderer::SetFallbackCamera` SHALL render PIE from `EditorCamera` whenever no scene `CameraComponent` is active.

#### Scenario: Project creation defaults, single-instance lock, and deterministic PIE stepping

- **WHEN** `SandboxEditor` opens a project with `configs/editor.json`, spawns a Cube, and invokes `PlaySession::Step(seconds, fixedDt)` on a scene lacking a `CameraComponent`
- **THEN** the second concurrent editor on that project is rejected by `editor.lock`, Cube creation uses `shapes/cube.glb` and the configured material UUID (failing cleanly if missing without creating an empty actor), `PlaySession::Step` advances an isolated runtime `World` deterministically to `Paused` without mutating authored layers, and `EditorRenderer` renders using the fallback `EditorCamera`

#### Scenario: Undo commands validate document session and component incarnations

- **WHEN** a `CommandService` history entry targets an Actor/component after the document session is rebound, closed, or a component is replaced at the same address
- **THEN** incarnation/session checks reject the stale command without mutating replacement storage or marking another document dirty

### Requirement: Native LayeredSceneDocument, Multi-Layer Collaboration & Domain Edit Extensions

`EditorCore` SHALL expose format-neutral `SceneDocument` and cross-DLL `SceneDocumentBackendRegistry` with multi-layer and Prefab collaboration hooks (`GetLayerPaths`, `GetActiveEditLayer`, `SetActiveEditLayer`, `AddSubLayer`, `RemoveSubLayer`, `ReorderSubLayer`, `SetLayerMuted`, `SaveActiveLayer`, `ReloadExternalChanges`, `InstantiatePrefab`, `SaveSelectionAsPrefab`). `Content.Editor` SHALL register native `LayeredSceneDocument` (`.world` Assembly Root, `.layer.world` sublayers, `.prefab.world` prefabs) as the default scene backend across all desktop platforms regardless of `SKY_BUILD_USD`, rejecting unversioned flat `.world` sources explicitly. Layer saves SHALL write atomically (temp + flush + atomic rename), `ReloadExternalChanges` SHALL hot-reload clean external edits while skipping dirty local layers, Undo/Redo commands SHALL bind to their creating `targetLayerPath` via `ScopedEditLayer` with sparse TRS-channel and single-property opinion snapshots, and `SceneChangeList` SHALL synchronize edits incrementally into the live edit `World` without full-World rebuilds. `EditorExtensionHost` SHALL dispatch domain edit preparation (`Aurora.Render.Editor` owning Aurora creators and atomic skeletal-mesh/skin/skeleton/pose binding transactions), `EditorHostServices` SHALL route plugin/MCP mutations into `LayeredSceneDocument`, and optional `SkyUsd.Editor` (`plugins/usd`) SHALL contribute only `File -> Export -> Export Scene as USD` when loaded.

#### Scenario: Sparse sublayer edit, external hot-reload, and USD-free scene authoring

- **WHEN** `SandboxEditor` runs with `SKY_BUILD_USD=OFF`, a user edits Translate in a stronger sublayer while an external collaborator updates a clean weaker `.layer.world`, and the user triggers reload and Undo
- **THEN** Translate authors only the `translate` channel (preserving weaker `orient`/`scale`), external changes update the live edit `World` incrementally without affecting PIE, Undo reverts only the command's original `targetLayerPath`, and zero USD menus or strings appear when `SkyUsd.Editor` is unloaded

#### Scenario: Domain edit extension prepares atomic skeletal binding transaction

- **WHEN** a user changes a `SkeletalMeshComponent`'s mesh or adds an animation component while `Aurora.Render.Editor` is registered
- **THEN** `EditorExtensionHost` commits all related mesh/skin/skeleton/pose updates as one undoable operation (compensating on failure without falling back to a raw property write)

### Requirement: Unified Action Chrome, Theme/Skin Scaling, Docking, Tooltips & Preferences

All editor toolbars, menus, context menus, viewers, and shortcuts SHALL be driven by `EditorActionRegistry` (`EditorAction` with snapshot-safe dynamic `enabled`/`visible`/`checkable`/`checked` state, scoped accelerators, and owner-lifetime guards) rendered through `EditorWidgets` `ActionBarBuilder`/`ToolBar`/`MenuBar`/`StatusBar` and `UiSkin` primitives using process-shared `UiTheme`/`UiMetrics`/`UiColors` (zero hardcoded pixels/colors). SVG icons (`engine/sandbox/resources/icons/*.svg`, resolved relative to the executable bundle) SHALL render icon-only in toolbars and cache rasterized bitmaps via Sandbox-private `UiIconCache` (`UiIconBuilder`/`nanosvg`, SHA-256 keyed, atomic writes, zero Framework DDC or engine SVG dependency). Every main and floating OS window SHALL multiply `deviceDPI × userUiScale` once, advance shared theme revisions to invalidate nested layout across DLLs, route per-window `winID` input and cross-window pointer-captured tab tear-out/re-dock against the toolkit-independent JSON-persisted dock layout model, and host an independent `TooltipHost` (500 ms hover delay, active modal/menu/picker/occlusion-aware roots, themed wrapped overlays via `UITooltipTarget`). `PreferencesDialog` SHALL render module-contributed reflected pages through `ReflectedFormView` over session-local history and injected `IPreferenceStorage`/`FilePreferenceStorage`, validating all candidates and persisting before guarded live publication with explicit partial-effect reporting and unknown-key preservation.

#### Scenario: Scoped chrome, multi-DPI floating surfaces, and delayed tooltips stay consistent

- **WHEN** a panel tears out into a floating OS window at a different DPI, the user changes `editor.uiScale` in `PreferencesDialog`, and hovers a toolbar icon or modal field for 500 ms
- **THEN** each surface computes `deviceDPI × userUiScale` independently with full theme-revision layout invalidation, `TooltipHost` displays a clamped themed overlay for only the active unoccluded input root (dismissing on press/scroll/key/occlusion), and `PreferencesDialog` persists via atomic replacement while preserving absent plugins' stored keys

#### Scenario: Expired action owner or reentrant chrome refresh remains memory-safe

- **WHEN** a shell or viewer is destroyed while copied `EditorAction` entries remain in `EditorActionRegistry`, or a predicate mutates registrations during refresh
- **THEN** expired owner guards make predicates return `false` and invocations inert, and generation-checked snapshots stop stale dispatch cleanly

### Requirement: Generic ReflectedFormView & Selection-Driven Inspector

All configuration, settings, component, and reflected asset-data UIs SHALL bind `PropertyObject`s (`void*` + `const TypeNode*`) to `EditorWidgets::ReflectedFormView` (zero hand-rolled per-config switch forms). `ReflectedForm` SHALL resolve `CommonPropertyKey` metadata (`LABEL`, `TOOLTIP`, `ORDER` applied before field construction, `CATEGORY`, `READONLY`, `RANGE_MIN/MAX/STEP`, `ASSET_TYPE`, `EDITOR_KIND`) via `PropertyEditorRegistry`, allocate nested struct and indexed sequence fields at stable final addresses (capturing non-copyable defaults safely without copying roots), isolate form-local widget registries/popups/drag capture, synchronize `PropertyChangeNotifier` and `CommandService` pre-layout without disrupting active edits, distinguish live `CancelInteractions` (restoring previews before Undo/Redo) from post-release `Abandon` via weak binding generations, and support optional domain-owned edit-command factories. `ReflectedInspectorPanel` (`IEditorPropertySource`) SHALL inspect the selected Actor's components as independent sections (Transform first) separated from the Outliner's Actor-only hierarchy, and `WorldConfigPanel` SHALL bind subsystem configs through the same generic form.

#### Scenario: Nested reflected struct/sequence editing, live preview undo, and safe rebinding

- **WHEN** a user edits a nested inline struct or sequence element in `ReflectedInspectorPanel`, opens a live color preview, and triggers Undo or switches documents
- **THEN** `CommandService` pre-traversal preparation cancels the live preview before Undo restores the prior value, nested parent chains propagate edits through stable field addresses as one undoable step, and document replacement abandons obsolete bindings before releasing component storage

#### Scenario: Non-copyable reflected root resets to defaults safely

- **WHEN** `ReflectedFormView` binds a non-copyable polymorphic component and the user resets a modified field to default
- **THEN** defaults are captured via registered constructor/deleter without copying the root, and reset/undo preserves the live object's identity

### Requirement: Asset Catalog, Off-Thread Cooking, Viewers & Domain Asset Editors

`EditorAssetCatalog` (`Singleton` in `EditorCore`) SHALL build a single-pass deterministic virtual folder tree from framework mount provenance (hiding manifests/sidecars, exposing writability, forward/reverse dependencies, and lock-safe snapshots), query live per-target product status via `CookConfig::ResolveBundleForTarget(target)` (mapping `SKIPPED` to `Ready`), and persist sparse per-target cook overrides into manifests. `AssetCookService::RequestCook` SHALL deduplicate and offload source snapshot prep and cook execution onto `AssetExecutor::PushCookTask` (`cookPool`, supporting generated children, layered `.world` scenes, and `AssetMutationService::Import(..., cook=true)` with zero UI-thread blocking disk I/O), while `AssetMutationService` preserves UUIDs on rename/move and rejects read-only engine mounts. Double-clicking an asset SHALL open its registered `IEditorAssetEditor` or the resizable modal `AssetViewerWidget` (deriving `AssetViewFlags::BUNDLE` per-target reflected cook forms with session-local persisted cook-setting undo history, `AssetViewFlags::DATA` reflected view or custom `IAssetViewProvider` registered via `EditorUi`, and suppressing `HIDDEN` types) with shared-device `IAssetPreviewProvider` sessions. Domain editors (`MaterialEditorView`, `MeshGeneratorDocument` with cross-DLL generator registry and bounded control-point recipes, `Animation` `GraphEditor`/`CharacterPreviewView`, `ParticleEditorView`, `LayeredSceneDocument`/`WorldConfigPanel`/`CurveEditor`) SHALL link `EditorWidgets`/`EditorUi` without linking `EditorShell`.

#### Scenario: Off-thread cook, sparse target override undo, and domain editor isolation

- **WHEN** a user opens a texture in `AssetViewerWidget`, edits one target's `maxSize` (followed by Undo), triggers Cook, and opens a Material in `MaterialEditorView`
- **THEN** only that target's sparse manifest override updates and reverts cleanly without affecting global scene undo history or sibling targets, `AssetCookService` cooks asynchronously on `cookPool` updating live status, and `MaterialEditorView` uses shared `UiSkin`/`UiTheme` without linking `EditorShell`

#### Scenario: Read-only engine mount blocks destructive asset mutations

- **WHEN** the selection contains read-only engine assets in the Asset Browser
- **THEN** Import, Rename, Move, Duplicate, Delete, and cook-override writes report disabled/refused without modifying files or manifests

### Requirement: Aurora Viewport, Picking, Gizmos, Camera Navigation & Profiler Telemetry

Editor viewports SHALL share the single Aurora `Device` and support runtime-switchable `TEXTURE` (default offscreen UI-composited) and `WINDOW` (dedicated native window + swapchain) presentations, keeping scene snapshots immutable across `Busy` backpressure. Edit mode SHALL drive an independent perspective `EditorCamera` (RMB look + frame-rate-independent WASD/QE flight + Shift boost, MMB pan, wheel dolly, Alt+LMB orbit, `F` frame, toolbar speed control) with focus/modal/text-field shortcut gating. Viewport picking SHALL run non-blocking, generation-validated two-level instance/BVH ray queries with producer-declared surface capabilities, distinct occluder vs selectable resolution, scoped `EditorProxy` and custom geometry-query providers, and explicit `Hit`/`Miss`/`Pending`/`Unsupported`/`Error` outcomes under gesture priority. Selected Actors SHALL display depth-aware union silhouettes (subdued occluded edges, zero cost when empty, bounds/pivot fallback for non-mesh/proxy selections) and customizable `IGizmoVisualProvider` translate/rotate/scale handles (`Q`/`W`/`E`/`R`/`X`/`G`/`Esc`, relative snapping, cancelable preview committing one local-Transform undo step). Live `FrameCompleted` telemetry SHALL feed `EditorShell::SetFrameStats` (StatusBar FPS), the `ViewportOverlayFlagBit::PROFILER` HUD overlay, and the docked FrameGraph Profiler panel with runtime GPU Timestamps (`IRenderer::SetGpuProfilingEnabled`) and Aliasing Mode (`IRenderer::SetTransientAliasingMode`) toggles.

#### Scenario: Viewport picking, gizmo manipulation, and depth-aware selection stay coherent across DPI changes

- **WHEN** a user clicks an overlapping transformed static mesh (or non-mesh `EditorProxy`) in a docked or floating viewport, drags a snapped translate handle, and cancels with Escape or commits on release
- **THEN** picking resolves the nearest world-space triangle (or overlay proxy) using the exact surface/camera snapshot without mutating selection on `Pending`/`Unsupported`, selection displays a depth-aware silhouette, Escape restores the pre-drag transform with zero history entry, and release commits exactly one undoable Transform command

#### Scenario: Live FrameGraph Profiler panel toggles GPU timestamps and aliasing mode at runtime

- **WHEN** the user toggles the Viewport Profiler HUD or switches **GPU Timestamps** and **Aliasing Mode (`Object`/`Heap`)** in the docked FrameGraph Profiler panel
- **THEN** `StatusBar` displays live FPS, the viewport HUD renders themed pass/memory/worker stats, and the panel invokes `IRenderer::SetGpuProfilingEnabled` / `SetTransientAliasingMode` updating per-pass GPU interval bars on subsequent frames without restarting the renderer
