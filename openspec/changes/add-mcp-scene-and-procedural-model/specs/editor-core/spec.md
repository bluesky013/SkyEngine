## ADDED Requirements

### Requirement: SceneDocument-First MCP Scene Authoring, Multi-Layer Collaboration, and Discovery
The editor MCP provider (`plugins/mcp/editor`) SHALL route scene reads, mutations, Undo/Redo, and saves through `EditorCore`'s `SceneDocument` and `IEditorPropertySource` contracts whenever a `SceneDocument` is bound via `EditorHostServices` (including layered OpenUSD scenes where `AllowsDirectWorldEditing()` is false), falling back to direct `World` editing only when no `SceneDocument` is bound and `EditorWorldContext::IsEditable()` is true. `plugins/mcp/editor` SHALL NOT depend on Aurora targets or headers.

#### Scenario: Layered SceneDocument edits succeed even when direct world editing is disabled
- **WHEN** an editable `SceneDocument` with `AllowsDirectWorldEditing() == false` is bound via `EditorHostServices::getSceneDocument`
- **THEN** `sky://editor/state` reports `editable: true` and `sceneMode: "SceneDocument"`, and `actor_create`, `actor_delete`, `actor_rename`, `actor_add_component`, `actor_remove_component`, `actor_set_parent`, `actor_duplicate`, `component_set_property` (including `clearOpinion: true`), `world_subsystem_set_enabled`, `scene_batch_edit`, `editor_undo`, `editor_redo`, and `world_save` execute through `SceneDocument` and invoke host `beforeSceneEdit`/`afterSceneEdit` hooks

#### Scenario: Read-only SceneDocument rejects mutating tools
- **WHEN** a read-only `SceneDocument` (`IsReadOnly() == true`, such as a legacy `.world`) is bound
- **THEN** mutating MCP tools return `McpErrorCode::CONFLICT_STATE` with the document's `GetReadOnlyReason()` without modifying the world

#### Scenario: Multi-layer sublayer workflow via MCP
- **WHEN** a client reads `sky://scene/layers` and invokes `scene_layer_manage` (`add_sublayer`, `set_active`, `save_active`, `reload_external`)
- **THEN** the active `SceneDocument` updates its sublayer stack and edit target layer (e.g. `agent.usda`) and refreshes host layer chrome

#### Scenario: Atomic batch edit with `$ref` aliases supports single-step Undo and failure rollback
- **WHEN** a client invokes `scene_batch_edit` with ordered operations referencing newly created actors via `$ref:<alias>`
- **THEN** all operations commit as a single `CommandService` transaction undoable in one `editor_undo` step; if any operation fails, previously executed operations in the batch roll back without modifying the `CommandService` history stack

#### Scenario: Hierarchy cycle reparenting is rejected
- **WHEN** `actor_set_parent` attempts to parent an actor under itself or one of its descendants
- **THEN** the tool returns `McpErrorCode::INVALID_REQUEST` without mutating the hierarchy

### Requirement: MCP Non-Blocking Async Cook Wait & Scene Lifecycle Tools
`asset_cook` SHALL allow single-asset cooks with optional `wait: true` at `EDITOR_SAFE` tier (keeping `all: true` gated at `ASSET_AND_CONSOLE`), completing asynchronously when `EditorAssetCatalog` reports `Ready` or `Failed` and cancelling cleanly with `McpErrorCode::CANCELLED` upon provider teardown. `world_open` and `world_create` SHALL open or create project-scoped scene documents via `EditorHostServices` while rejecting requests during Play-In-Editor.

### Requirement: Aurora-Owned Procedural Model, Typed Material, and Import MCP Tools
Aurora's editor extension (`engine/aurora/editor/mcp` -> `Aurora.Editor.Mcp.Static`, registered symmetrically by `AuroraEditorModule` into `McpRegistry`) SHALL expose `material_inspect`, `material_create_instance`, `model_create_procedural`, `model_edit_procedural`, and `model_import`, gated through `AssetMutationService` writable-mount checks.

#### Scenario: Material instance creation validates against parent `.mat` schema via MaterialReflection
- **WHEN** `material_create_instance` targets a parent `.mat` registered in `AssetDataBase`
- **THEN** it validates property names and `MaterialPropertyType` against the parent `.mat` (rejecting unknown properties or type mismatches) and serializes `.mati` via Aurora's `MaterialInstanceSource` JSON codec so `AuroraMaterialInstanceBuilder` cooks it without wire mismatches; when the parent `.mat` source is absent from `AssetDataBase`, explicit property `type` strings are required (no untyped JSON shape inference)

#### Scenario: Procedural model creation spawns or attaches StaticMeshComponent through SceneDocument
- **WHEN** `model_create_procedural` is invoked with `spawnActor: true` or `attachToActorUuid`
- **THEN** scene editability is validated before writing the `.skymesh` source, and actor creation, `StaticMeshComponent` attachment, and `mesh`/`material` binding execute through `SceneDocument` + `IEditorPropertySource` inside a single undoable `CommandService` transaction

#### Scenario: Incremental procedural edit preserves Asset UUID
- **WHEN** `model_edit_procedural` patches an existing writable `.skymesh` source via `upsertNodes` or `removeNodeIds`
- **THEN** the updated recipe is validated before saving, written in place preserving the existing Asset UUID, and returns updated bounds and triangle/vertex counts
