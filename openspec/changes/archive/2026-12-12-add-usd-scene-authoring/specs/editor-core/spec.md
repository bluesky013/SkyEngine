## ADDED Requirements

### Requirement: SceneDocument backend abstraction with lightweight multi-layer collaboration hooks

`EditorCore` SHALL expose a toolkit-independent `SceneDocument` and cross-DLL `SceneDocumentBackendRegistry` supporting pluggable scene formats while keeping legacy `.world` documents read-only with explicit import into layered `.usda`. `SceneDocument` SHALL provide lightweight multi-layer hooks (`GetLayerPaths`, `GetActiveEditLayer`, `SetActiveEditLayer`, `AddSubLayer`, `SaveActiveLayer`, `ReloadExternalChanges`) without leaking OpenUSD SDK types into `EditorCore` or `SandboxModule`.

#### Scenario: Legacy world remains read-only and imports to layered USD
- **WHEN** a legacy `.world` file is opened or imported in the editor
- **THEN** opening SHALL remain read-only while explicit import SHALL create a valid Assembly Root `.usda` plus `layers/<stem>/base.usda`

### Requirement: Layer-bound Undo/Redo, cross-layer editing, and unified Inspector routing in UsdSceneDocument

`UsdSceneDocument` SHALL manage a single live `UsdSceneStage` and bind every Undo/Redo command to the `targetLayerPath` active when the command was created via `ScopedEditLayer`. All Inspector property edits and component add/remove commands SHALL route through `UsdComponentAdapterRegistry` with sparse authoring, `DELETE_SUBTREE` SHALL restore exact edit-layer specs or clear deactivation on Undo, `REPARENT` SHALL preserve world transform, `DUPLICATE_SUBTREE` SHALL materialize composed subtrees across sublayers using the requested entity UUID, and `RemovePrim` SHALL deactivate prims defined in weaker layers rather than resurrecting them.

#### Scenario: Undo after switching active edit layer never pollutes the new layer
- **WHEN** a user edits a prim in `base.usda`, switches the active edit layer to `agent.usda`, and invokes Undo
- **THEN** Undo SHALL revert the edit in `base.usda` while leaving `agent.usda` completely unmodified

#### Scenario: Inspector edits on Transform, Camera, Light, and generic components (including nested structs and sequences) persist with ClearOpinion and Undo
- **WHEN** a user edits `TransformComponent`, `CameraComponent`, `DirectLightComponent`, or a generic reflected component / World subsystem config field (including nested structs, `Uuid[]`/packed arrays, and `:count`/`:i0:*` struct sequences) through `IEditorPropertySource::MakeEditCommand` or `MakeConfigEditCommand`
- **THEN** the edit SHALL author the corresponding USD schema, `sky:comp:*`, or `sky:cfg:*` attribute(s), support prefix-aware `CanClearOpinion` / `MakeClearOpinionCommand` (and config equivalents), and remain reflected in the live edit `World` with lossless Undo/Redo

### Requirement: Atomic layer saves, conflict-aware external reload, isolated PIE, and unified layer chrome

Saving USD layers SHALL write atomically (temp file + rename) so concurrent collaborators or AI agents never read truncated files, and `SaveActiveLayer` SHALL persist only the active edit layer. `ReloadExternalChanges` SHALL reload clean layers modified externally while reporting dirty layers skipped due to unsaved local edits. PIE SHALL run an isolated `World` captured from the edit `World` without mutating authored USD layers. Editor layer actions (`File -> USD Layers`, `Save Active Layer`, `New Work Sublayer`, dynamic layer switching, `Reload External USD Layers`) SHALL register exclusively through `EditorActionRegistry`.

#### Scenario: External sublayer edit hot-reloads while Play world stays isolated
- **WHEN** an external user or AI agent updates a clean sublayer on disk and the user triggers reload
- **THEN** the edit `World` SHALL reflect the updated composed values
- **AND** mutating actors inside an active Play session SHALL leave the edit `World` and authored `.usda` layers unchanged
