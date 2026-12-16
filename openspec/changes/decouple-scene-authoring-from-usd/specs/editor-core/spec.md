## REMOVED Requirements

### Requirement: Layer-bound Undo/Redo, cross-layer editing, and unified Inspector routing in UsdSceneDocument
**Reason**: Direct live editing of `.usda` documents via `UsdSceneDocument` is removed so editor authoring is fully decoupled from OpenUSD; native layered scene editing is now provided by `LayeredSceneDocument` in `Content.Editor`, while `SkyUsd.Editor` only provides optional OpenUSD export/import actions.
**Migration**: Open and author native layered `.world` scenes via `LayeredSceneDocument`; import external `.usda`/`.usd` via `File -> Import -> Import OpenUSD Scene...` and export via `File -> Export -> Export Scene as OpenUSD...`.

## MODIFIED Requirements

### Requirement: SceneDocument backend abstraction with lightweight multi-layer collaboration hooks

`EditorCore` SHALL expose a toolkit- and format-neutral `SceneDocument` and cross-DLL `SceneDocumentBackendRegistry` without hardcoding `.usda` or `"USD"` in `EditorCore`, `Content.Editor`, or `SandboxModule`. `SceneDocument` SHALL provide multi-layer and Prefab collaboration hooks (`GetLayerPaths`, `GetActiveEditLayer`, `SetActiveEditLayer`, `AddSubLayer`, `RemoveSubLayer`, `ReorderSubLayer`, `SetLayerMuted`, `IsLayerMuted`, `SaveActiveLayer`, `ReloadExternalChanges`, `InstantiatePrefab`, `SaveSelectionAsPrefab`). `Content.Editor` SHALL register native `LayeredSceneDocument` for `.world` as the default creatable and editable scene backend across all desktop platforms regardless of `SKY_BUILD_USD`, while legacy flat `.world` documents SHALL open read-only with explicit one-click upgrade to layered `.world`.

#### Scenario: Editor creates and edits layered scenes without OpenUSD enabled
- **WHEN** `SandboxEditor` runs with `SKY_BUILD_USD=OFF` (including on Linux) and the user invokes `File -> New Scene...`
- **THEN** the editor SHALL create a valid layered `<scene>.world` Assembly Root plus `layers/<stem>/base.layer.world` and open it for full editing
- **AND** opening a legacy flat `.world` SHALL remain read-only with an explicit upgrade action to layered `.world`

### Requirement: Atomic layer saves, conflict-aware external reload, isolated PIE, and unified layer chrome

Saving native scene layers SHALL write atomically (temp file + flush + atomic rename) so concurrent collaborators or AI agents never read truncated files, `SaveActiveLayer` SHALL persist only the active edit layer, and `Save` (including `EditorHostServices::saveWorld`) SHALL persist all dirty layers including the Assembly Root. `ReloadExternalChanges` SHALL reload clean layers and referenced Prefabs modified externally while reporting dirty layers skipped due to unsaved local edits. PIE SHALL run an isolated `World` captured from the edit `World` without mutating authored layers. Editor layer and Prefab chrome (`File -> Scene Layers`, `Save Active Layer`, `New Work Sublayer`, dynamic layer switching/mute/reorder, `Reload External Layers`, `Prefabs`) SHALL register through `EditorActionRegistry` with neutral labels; optional `SkyUsd.Editor` SHALL only inject `File -> Export -> Export Scene as OpenUSD...` and `File -> Import -> Import OpenUSD Scene...` when loaded.

#### Scenario: External sublayer edit hot-reloads while Play world stays isolated and USD menu is plugin-only
- **WHEN** an external collaborator or AI agent updates a clean `.layer.world` or `.prefab.world` on disk and the user triggers reload
- **THEN** the edit `World` SHALL reflect the updated composed values while any active Play session stays isolated
- **AND** when `SkyUsd.Editor` is unloaded, no USD-specific menu items or error strings SHALL appear in the editor

## ADDED Requirements

### Requirement: Native LayeredSceneDocument provides incremental World projection, sparse channel/property Undo, and MCP host bridge

`LayeredSceneDocument` SHALL manage a live native `SceneStage` and bind every Undo/Redo command to the `targetLayerPath` active when the command was created via `ScopedEditLayer`. Transform edits SHALL author and restore only the modified TRS channel(s) (`translate`/`orient`/`scale`) without stamping untouched channels; property edits and `ClearOpinion` commands SHALL snapshot and restore only the targeted property opinion (never overwriting sibling properties or child prims); `DELETE_SUBTREE` SHALL restore exact edit-layer specs or clear deactivation on Undo; and `REPARENT` SHALL preserve world transform. `LayeredSceneDocument` SHALL consume `SceneChangeList` to synchronize Transform, displayName, single-component properties, and local actor additions/removals incrementally into the live edit `World` without full-World destruction/rebuild. `EditorHostServices` SHALL bridge editor plugin/MCP actor mutations into `LayeredSceneDocument` commands on the active edit layer so MCP tools remain fully operable on layered scenes.

#### Scenario: Sparse Transform edit, incremental Inspector edit, and MCP actor creation work without World rebuild or layer pollution
- **WHEN** a user drags Translate in a stronger sublayer, edits a Light intensity in the Inspector, and invokes an MCP actor mutation on a `LayeredSceneDocument`
- **THEN** the Transform edit SHALL author only `translate` (preserving weaker/Prefab `orient` and `scale`), the Light edit SHALL update the live component without incrementing full `projectionGeneration` rebuilds, and the MCP mutation SHALL author onto the active edit layer with full Undo/Redo support
- **AND** switching the active edit layer and invoking Undo SHALL revert only the originally bound layer
