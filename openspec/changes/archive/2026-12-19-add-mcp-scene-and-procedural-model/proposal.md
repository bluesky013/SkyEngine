# Proposal: Add SceneDocument-First MCP Scene Authoring & Aurora Procedural Model/Material Tools

## Why

AI-assisted authoring through SkyEngine's native MCP server needed three architectural upgrades to work cleanly with SkyEngine's OpenUSD layered `SceneDocument` architecture and domain-owned module boundaries:

1. **SceneDocument-First Scene Authoring & Multi-Layer Collaboration**: Real editable scenes in `SandboxEditor` are OpenUSD layered `SceneDocument` instances (`AllowsDirectWorldEditing() == false`), while legacy `.world` files are read-only (`IsReadOnly() == true`). All MCP scene mutations must therefore route through `SceneDocument` (`MakeStructureCommand`, `MakeComponentCommand`, `MakeTransformCommand`, `IEditorPropertySource::MakeEditCommand`/`MakeClearOpinionCommand`, `MakeSubSystemEnabledCommand`) and expose multi-layer collaboration (`sky://scene/layers`, `scene_layer_manage` for `agent.usda` workflows), plus discovery resources (`sky://editor/actor-creators`, `sky://editor/component-types`, `sky://world/subsystems`), component/hierarchy/rename/duplicate/batch-undo tools, and async `asset_cook(wait: true)`.
2. **Engine-Native Procedural Modeling (`.skymesh`)**: Generating 3D assets directly inside the engine without external DCC/glTF round-trips requires a lightweight Core-only modeling & recipe kernel (`AuroraProcedural.Static`) and an `AuroraProceduralMeshBuilder` cooking `.skymesh` directly into `AuroraMesh` products through `MeshAssembler` + `MeshOptimizer` + `MeshAssetWriter`.
3. **Domain-Owned Aurora MCP Provider (`Aurora.Editor.Mcp.Static`)**: Model and material authoring tools (`material_inspect`, `material_create_instance`, `model_create_procedural`, `model_edit_procedural`, `model_import`) belong to Aurora—not `plugins/mcp/editor`—so `plugins/mcp/editor` stays strictly Aurora-free while Aurora's MCP tools consume `Aurora.Assets.Static`'s real `MaterialAssetData` / `MaterialInstanceSource` / `MaterialReflection` JSON codecs with parent `.mat` schema validation (zero hardcoded wire indices or untyped JSON type-guessing).

## What Changes

- **Host SceneDocument Hooks (`EditorCore` / `SandboxModule`)**:
  - Extended `EditorHostServices` with `getSceneDocument`, `beforeSceneEdit`, and `afterSceneEdit` (forward-declared `SceneDocument` only; zero USD/Aurora/UI headers in `EditorCore`).
  - Wired these callbacks in `SandboxEditorSetup.cpp` (`worldDocument.get()`, `viewportController->Cancel()`, `BindWorldEditor` + `RefreshLayerActions` + `RefreshOpinionActions` + `RefreshDocumentInfo`).
- **SceneDocument-First MCP Scene Authoring (`plugins/mcp/editor` -> `McpEditor.Static`)**:
  - Kept `McpEditor.Static` strictly zero-Aurora-dependency (`Mcp`, `Script`, `EditorCore`, `Framework` only).
  - Refactored `actor_create`, `actor_delete`, `component_set_property` (added `clearOpinion: true`), `editor_undo`, `editor_redo`, `world_save`, and `sky://editor/state` / `sky://world/hierarchy` to route through `SceneDocument` when bound (falling back to direct `World*` only for headless `World`-only tests).
  - Added read-only discovery resources: `sky://scene/layers`, `sky://editor/actor-creators`, `sky://editor/component-types`, `sky://world/subsystems`.
  - Added `scene_layer_manage`, `actor_rename`, `actor_add_component` (auto-enabling required subsystems on `SceneDocument`), `actor_remove_component`, `actor_set_parent` (with cycle detection), `actor_duplicate`, `world_subsystem_set_enabled`, and atomic `scene_batch_edit` (`$ref:<alias>`, rollback on failure, single-step Undo/Redo).
  - Enhanced `asset_cook` with non-blocking async `wait: true` and safe teardown cancellation.
- **Procedural Modeling Kernel & `.skymesh` Cook Builder (`engine/aurora/cook`)**:
  - Added Core-only `AuroraProcedural.Static` under `engine/aurora/cook/procedural/` (`ProceduralGeometry.{h,cpp}`, `ProceduralMeshRecipe.{h,cpp}`).
  - Added `AuroraProceduralMeshBuilder` under `engine/aurora/cook/mesh/` cooking `.skymesh` into `AuroraMesh` products, registered in `AuroraCookModule::RegisterMeta()`.
- **Aurora-Owned Model & Material MCP Provider (`engine/aurora/editor/mcp` -> `Aurora.Editor.Mcp.Static`)**:
  - Added `AuroraMcpProvider` (`sky.mcp.aurora`), linked by `Aurora.Render.Editor` and symmetrically registered/unregistered in `AuroraEditorModule::Init`/`Shutdown` into `sky::mcp::McpRegistry::Get()`.
  - Implemented `material_inspect`, `material_create_instance` (strict parent `.mat` schema validation + `MaterialReflection` codec, zero untyped guessing), `model_create_procedural` (with optional `SceneDocument`-routed `spawnActor` / `attachToActorUuid` + Undo), `model_edit_procedural` (UUID-preserving incremental patch), and `model_import`.

## Non-Goals

- Gameplay script language backend selection (Lua / C# / Python) is deferred to a separate change.
- Boolean CSG and skeletal rigging in `.skymesh` recipes are deferred beyond this PoC.
