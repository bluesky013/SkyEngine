# Design: SceneDocument-First MCP Scene Authoring & Aurora Procedural Model/Material Tools

## Architecture & Module Boundaries

- **EditorCore Scene Hooks (`engine/sandbox/core` & `engine/sandbox/module`)**:
  - `EditorHostServices` exposes `getSceneDocument`, `openWorld`, `createWorld`, `beforeSceneEdit`, `afterSceneEdit(bool rebuildBindings)`, and `viewportManager` using only forward declarations.
  - `SandboxModule` binds `worldDocument.get()`, `viewportManager` (tracking live `"viewport"` size), project-confined `openWorld`/`createWorld` callbacks, cancels active gizmo drags in `beforeSceneEdit`, and refreshes world bindings / layer actions / opinion actions / document info in `afterSceneEdit`.
- **SceneDocument-First MCP Editor Provider (`plugins/mcp/editor` -> `McpEditor.Static`)**:
  - Links ONLY `Mcp`, `Script`, `EditorCore`, and `Framework` (zero Aurora, USD, or UI dependencies).
  - All scene mutations resolve an `EditableSceneContext` (`RequireEditableScene`):
    - Rejects edits while Play-In-Editor is active or when `SceneDocument::IsReadOnly()` is true (surfacing `GetReadOnlyReason()`).
    - Routes edits through `SceneDocument` (`MakeStructureCommand`, `MakeComponentCommand`, `MakeTransformCommand`, `GetPropertySource()->MakeEditCommand`/`MakeClearOpinionCommand`, `MakeSubSystemEnabledCommand`) even when `AllowsDirectWorldEditing() == false` (the standard OpenUSD scene mode).
    - Falls back to direct `World*` undo commands only when no `SceneDocument` is bound and `EditorWorldContext::IsEditable()` is true (headless `World`-only tests).
  - `scene_layer_manage` and `sky://scene/layers` expose `SceneDocument`'s multi-layer hooks (`GetLayerPaths`, `GetActiveEditLayer`, `SetActiveEditLayer`, `AddSubLayer`, `SaveActiveLayer`, `ReloadExternalChanges`) so AI workflows can author into isolated sublayers (e.g. `agent.usda`).
  - `scene_batch_edit` executes up to 512 operations sequentially, rolls back executed commands locally on any failure without polluting `CommandService`, and commits a single `McpPreExecutedBatchCommand` only on full success; `actor_delete` accepts canonical `actorUuid` (plus backward-compatible `uuid`).
  - `world_open` and `world_create` allow Tier 1 agents to open or create new project-scoped scene documents (rejecting edits during PIE and confining destinations to `assets/`).
  - `asset_search` traverses `EditorAssetCatalog::GetTree()` when `type` is empty so untyped searches cover all registered assets regardless of extension type; `viewport_set_camera` validates radian `verticalFov` in `(0, pi)`, accepts `verticalFovDeg`, and derives look-at `yaw`/`pitch`/`orbitDistance` when `position` and `focusTarget` are both provided.
  - `asset_cook(wait: true)` is Tier 1 (`EDITOR_SAFE`) for single-asset cooks (while `all: true` stays Tier 2 `ASSET_AND_CONSOLE`), subscribes to `EditorAssetCatalog::AddObserver` before enqueuing `RequestCook`, resolves on `Ready`/`Failed`, and cancels with `McpErrorCode::CANCELLED` during `McpEditorProvider::Unregister()`.
- **Procedural Modeling & `.skymesh` Kernel (`engine/aurora/cook/procedural` -> `AuroraProcedural.Static`)**:
  - Links ONLY `Core` (desktop `SKY_DEVELOP` only, zero Assimp/STB/RHI/Framework dependencies).
  - Evaluates hierarchical `group` + primitive ops (`box`, `sphere`, `cylinder`, `cone`, `capsule`, `plane`, `torus`, `stairs`, `arch`, `extrude`, `lathe`, `sweep`, `raw_mesh`), organic signed-distance sculpting (`sdf_sculpt`: Surface Nets with 8x8x8 coarse block culling, smooth booleans, Taubin smoothing, analytical surface projection, directional `fur`/`fbm`/`ridged` detail relief, and `paint` material-slot partitioning), and modifiers (`mirror`, `linear_array`, `radial_array`, `taper`, `twist`, `bend`, `noise_displace`, `smooth_normals`, `flat_normals`) with pivot alignment (`origin` / `bottom_center` / `center`), plus incremental patching (`PatchProceduralMeshRecipeJson`).
- **Aurora Cook Integration (`engine/aurora/cook`)**:
  - `AuroraProceduralMeshBuilder` cooks `.skymesh` directly into `AuroraMesh` via `MeshAssembler` + optional `MeshOptimizer` + `WriteMeshAsset` / `BindMeshMaterials`, explicitly declaring `GetVersion() == 1` and `IsPlatformDependent() == false`.
  - Registered in `AuroraCookModule::RegisterMeta()` sharing `DefinitionMeshPresets()`.
- **Aurora-Owned MCP Provider (`engine/aurora/editor/mcp` -> `Aurora.Editor.Mcp.Static`)**:
  - Static library (`POSITION_INDEPENDENT_CODE ON`) linking `Aurora.Assets.Static`, `AuroraProcedural.Static`, `Mcp`, `EditorCore`, `Framework`, and `Core` (zero UI, RHI, or Renderer dependencies; single compilation owner separate from `engine/aurora/editor/src/*`).
  - Linked into `Aurora.Render.Editor` and registered/unregistered symmetrically into process-wide `sky::mcp::McpRegistry::Get()` inside `AuroraEditorModule::Init`/`Shutdown`.
  - `material_inspect` and `material_create_instance` use `Aurora.Assets.Static`'s registered `MaterialAssetData` and `MaterialInstanceSource` JSON codecs (`JsonInputArchive::LoadValueObject` / `JsonOutputArchive::SaveValueObject` via `MaterialReflection.cpp`), validating property names and `MaterialPropertyType` against the parent `.mat` schema when present in `AssetDataBase` and requiring explicit `type` otherwise (never guessing wire types from untyped JSON shapes).
  - `model_create_procedural` pre-validates editable scene constraints before writing `.skymesh` when `spawnActor` or `attachToActorUuid` is requested, and routes `StaticMeshComponent` creation and `mesh`/`material` binding through `SceneDocument` + `IEditorPropertySource` inside an undoable `CommandService` transaction.

## Error Handling & Safety

- Zero `throw`, `try/catch`, or `dynamic_cast`.
- Contiguous enums validate exclusive `END` upper bounds before casting.
- All scene mutations enforce PIE and `SceneDocument::IsReadOnly()` guards and record undoable transactions in `CommandService`.
- All asset writes enforce writable-mount boundaries via `AssetMutationService::SaveGeneratedSource` / `Import` and validate recipes/schemas before writing to disk.
