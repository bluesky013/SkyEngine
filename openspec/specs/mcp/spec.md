# mcp Specification

## Purpose

Define SkyEngine's opt-in Model Context Protocol architecture across `engine/mcp` (`Mcp`), `plugins/mcp` (`McpIpc.Static`, `McpServer.Static`, `McpModule`, `McpEditor.Static`, `McpEditorModule`), native C++ `SkyMcpBridge` (`tools/sky_mcp`), and domain MCP toolsets (`Aurora.Editor.Mcp.Static`, `Animation.Editor.Mcp.Static`, `Particle.Editor.Mcp.Static`): transport-free cross-DLL tool/resource contracts, reflection-driven JSON Schema generation, authenticated local-only IPC with permission-tier safe-point dispatch, `SceneDocument`-first scene/cook/PIE/viewport tooling, and procedural model, material, animation, and particle authoring surfaces.

## Requirements

### Requirement: Transport-Free Engine MCP Interface, Cross-DLL Registry & Reflection Schema Builder

`engine/mcp` SHALL provide a static `Mcp` interface library linking only `Framework` and `Core` (zero plugin, UI, render, or network dependencies), exposing process-wide `Singleton<McpRegistry>` for symmetric cross-DLL `RegisterTool`/`RegisterResource` and provider unregistration (rejecting duplicate tool names and removing each provider's entries on `Shutdown()`). All contiguous MCP enums (`McpErrorCode`, `McpPermissionTier`: `READ_ONLY`, `EDITOR_SAFE`, `ASSET_AND_CONSOLE`, `SCRIPT_EXEC`; `McpContentBlock::Type`: `TEXT`, `IMAGE`, `RESOURCE_LINK`) SHALL define exclusive `END` sentinels validated before casting without overwriting existing caller outputs. `McpSchemaBuilder` SHALL deterministically convert registered `SerializationContext` `TypeNode` graphs (primitives, enums, nested structs, `Sequence`, `FixedArray`, `Optional`, `Associative`, and `CommonPropertyKey` range/asset metadata, guarding recursive cycles) into JSON Schema Draft 2020-12 without per-type hand-written schema code.

#### Scenario: Cross-DLL provider lifecycle and exclusive END enum validation

- **WHEN** core, editor, Aurora, Animation, and Particle modules register tools/resources into `McpRegistry` during `Init()` and an external IPC payload supplies `McpErrorCode::END` or an out-of-range integer
- **THEN** `McpRegistry` exposes all unique tools uniformly across DLLs, rejects duplicate names, unregisters each owner cleanly on `Shutdown()`, and enum parsing rejects out-of-range/END values without modifying existing output

#### Scenario: Reflection metadata generates deterministic JSON Schema

- **WHEN** `McpSchemaBuilder` inspects registered structs containing numeric ranges, enums, sequences, and nested structs
- **THEN** it emits deterministic JSON Schema matching exact primitive types, enum labels/values, range bounds, and item schemas while terminating safely on recursive graphs

### Requirement: Authenticated Local IPC Server, Safe-Point Pump & Native C++ SkyMcpBridge

When `SKY_BUILD_MCP=ON` and `SKY_DEVELOP=ON`, `plugins/mcp` (`McpIpc.Static`, `McpServer.Static`, `McpModule`) SHALL serve a local-only JSON-Lines IPC endpoint (Windows Named Pipe restricted to current-user SID rejecting remote clients; POSIX `0600` Unix Domain Socket) requiring a per-session 256-bit bearer token published atomically to `<project>/.sky/mcp-endpoint.json`, enforcing payload/queue bounds, and excluding all MCP server/plugin targets from Shipping builds (`SKY_DEVELOP=OFF` or `SKY_BUILD_MCP=OFF`). Core runtime tools/resources (`sky://engine/info`, `sky://reflection/types`, `sky://reflection/type/{name}`, `sky://console/cvars`, `sky://script/backends`; `reflection_describe`, `cvar_get`, `cvar_list`, `console_exec`, `script_eval` resolving backends dynamically via `ScriptBackendRegistry` without hardcoding `"python"`) and all registered providers SHALL execute strictly on the main thread inside frame-budgeted `McpServer::Pump()` safe points after `McpPermissionTier` checks, enforcing per-request async `timeoutMs` (`McpErrorCode::TIMEOUT`) and cancelling pending work on `Shutdown()` (`McpErrorCode::CANCELLED`) before joining the IPC thread and removing the endpoint file. `tools/sky_mcp` SHALL provide the native C++ `SkyMcpBridge` executable (sharing `McpIpc.Static`, zero Python runtime dependency) speaking MCP JSON-RPC 2.0 over `stdio`, auto-discovering `<project>/.sky/mcp-endpoint.json`, authenticating via `sky/auth`, preserving MCP client sessions across engine restarts (returning `-32001` offline errors while stopped and auto-reconnecting on restart), and relaying `notifications/resources/updated` and `TEXT`/`IMAGE`/`RESOURCE_LINK` content blocks verbatim.

#### Scenario: Unauthorized/disallowed requests fail closed and hanging async tools time out cleanly

- **WHEN** an IPC client sends a missing/invalid bearer token, an oversized payload, a Tier 3 `script_eval` call while the host runs at `EDITOR_SAFE`, or an async tool that exceeds `timeoutMs`
- **THEN** auth/size failures return `UNAUTHORIZED`/`INVALID_REQUEST` on the IO thread without queueing to main, disallowed tiers return `FORBIDDEN_TIER` before invocation, and timed-out or shutdown-interrupted async calls complete with `TIMEOUT` or `CANCELLED`

#### Scenario: Native C++ SkyMcpBridge survives editor restart and relays image blocks

- **WHEN** `SandboxEditor` exits and restarts while an MCP client stays connected to `SkyMcpBridge` over `stdio`
- **THEN** `SkyMcpBridge` remains connected without Python, returns JSON-RPC `-32001` while offline, automatically re-authenticates against the new `<project>/.sky/mcp-endpoint.json` upon restart, and relays structured `image` and `text` blocks verbatim

### Requirement: Editor Host Services, SceneDocument Authoring, Async Cook, PIE Step & Viewport Capture

`McpEditorModule` (`plugins/mcp/editor` -> `McpEditor.Static`, zero Aurora/UI deps) SHALL consume editor services and project-root updates strictly from `EditorCore`'s `EditorHostServiceRegistry` and forward project-root transitions to `McpServer` via `McpRegistry` hooks (maintaining one-way plugin -> engine boundaries). Scene resources (`sky://world/hierarchy`, `sky://world/actor/{uuid}`, `sky://editor/state`, `sky://scene/layers`, `sky://editor/actor-creators`, `sky://editor/component-types`, `sky://world/subsystems`) and tools (`world_query_actors`, `world_open`, `world_create`, `world_save`, `scene_layer_manage`, `actor_create`/`delete`/`rename`/`duplicate`/`set_parent`/`add_component`/`remove_component`, `component_get_property`/`set_property` with `clearOpinion`, `world_subsystem_set_enabled`, atomic `scene_batch_edit` with `$ref:<alias>` rollback, `editor_undo`/`redo`) SHALL route through `SceneDocument` and `IEditorPropertySource` whenever a `SceneDocument` is bound, commit mutations via `CommandService` `"MCP: <tool>"` transactions with `PropertyChangeNotifier` updates and `LogService` audit entries, reject hierarchy cycles (`INVALID_REQUEST`), and reject edit mutations on read-only documents or during PIE (`CONFLICT_STATE`). Editor host tools SHALL further expose `asset_search`, async `asset_cook` (single-asset `wait: true` at `EDITOR_SAFE`, `all: true` at `ASSET_AND_CONSOLE`, cancelling cleanly on teardown), writable-mount-checked `asset_mutate`, `logs_query`, `profiler_snapshot`, `pie_control` (including bounded deterministic `action: "step"` via `PlaySession::Step`), `viewport_set_camera`, and async `viewport_capture` returning `IMAGE` blocks.

#### Scenario: Layered SceneDocument batch edit, multi-layer management, and PIE guard

- **WHEN** a client manages sublayers via `scene_layer_manage`, executes `scene_batch_edit` with `$ref:<alias>` actor creation/component edits, and later attempts an edit mutation during PIE
- **THEN** `scene_batch_edit` commits atomically onto the active edit layer as one undoable `CommandService` transaction (rolling back cleanly without history pollution if any step fails), and PIE-active edit mutations return `McpErrorCode::CONFLICT_STATE`

#### Scenario: Deterministic PIE step followed by async viewport capture

- **WHEN** a client invokes `pie_control` (`action: "step"`, valid `seconds` in `(0, 10]`, `fixedDt` in `[1/240, 0.25]`, `<= 600` steps), `viewport_set_camera`, and `viewport_capture`
- **THEN** the runtime world advances deterministically to `Paused`, fallback camera updates apply when no scene `CameraComponent` is active, and `viewport_capture` resolves asynchronously with an `IMAGE` content block

### Requirement: Aurora Procedural Model, Typed Material & Import MCP Tools

`Aurora.Editor.Mcp.Static` (`engine/aurora/editor/mcp`, registered symmetrically on `McpRegistry` by `AuroraEditorModule`) SHALL expose `material_inspect`, `material_create_instance`, `model_create_procedural`, `model_edit_procedural`, and `model_import`, enforcing `AssetMutationService` writable-mount checks before writing any source file. `material_create_instance` SHALL validate property names and `MaterialPropertyType` against the parent `.mat` via `MaterialReflection` (requiring explicit property `type` strings when parent source is absent) and serialize `.mati` via `MaterialInstanceSource`; `model_create_procedural` SHALL validate scene editability before disk writes when spawning/attaching a `StaticMeshComponent` through `SceneDocument` + `CommandService`, and `model_edit_procedural` SHALL patch `.skymesh` recipes (`upsertNodes`/`removeNodeIds`) in place preserving the existing Asset UUID.

#### Scenario: Validated material instance and UUID-preserving procedural model workflow

- **WHEN** a client creates a `.mati` via `material_create_instance`, generates and spawns a `.skymesh` via `model_create_procedural`, and patches it via `model_edit_procedural`
- **THEN** unknown or type-mismatched material properties are rejected before writing, `model_create_procedural` saves `.skymesh` and binds `StaticMeshComponent` in one undoable transaction, and `model_edit_procedural` validates the patched recipe before saving in place with the original Asset UUID preserved

### Requirement: Animation & Particle Reflection-Driven Domain MCP Surfaces

Domain editor MCP libraries SHALL register symmetrically onto `McpRegistry` without adding UI or cross-subsystem coupling:
- **`Animation.Editor.Mcp.Static`** (`engine/animation/editor/mcp`, linking `Animation`, `Animation.Authoring.Static`, `Animation.Assets.Static`, `Mcp`, `EditorCore`, `Framework`, `Core` — zero UI/World/Aurora/USD deps, registered by `AnimationEditorModule`) SHALL expose 6 read-only Resources (`sky://animation/schema`, `sky://animation/assets`, `sky://animation/skeleton/{assetUuid}`, `sky://animation/clip/{assetUuid}`, `sky://animation/graph/{assetUuid}`, `sky://animation/runtime/world`) and 7 Tools (`animation_skeleton`, `animation_skin`, `animation_clip`, `animation_clip_inspect`, `animation_graph`, `animation_scene_edit`, `animation_preview`) with pre-disk validation, UUID-preserving `AssetMutationService::SaveGeneratedSource`, atomic `SceneDocument`/`CommandService` bindings, and live playback telemetry.
- **`Particle.Editor.Mcp.Static`** (registered by `Particle.Editor`) SHALL expose 5 Resources (`sky://particle/schema`, `sky://particle/systems`, `sky://particle/system/{assetUuid}`, `sky://particle/system/{assetUuid}/emitter/{emitterName}`, `sky://particle/runtime/world`) and 6 Tools (`particle_system_inspect`, `particle_system_create`, `particle_system_edit`, `particle_emitter_edit_stage`, `particle_instance_edit`, `particle_create_texture`) generating JSON Schema directly from `SerializationContext` via `McpSchemaBuilder`, validating and compiling multi-emitter 5-stage `.particle` systems before UUID-preserving saves, committing `ParticleComponent` overrides via `SceneDocument`/`CommandService`, and reporting per-emitter GPU/CPU fallback and budget telemetry.

#### Scenario: Animation and Particle MCP tools validate and compile before disk writes

- **WHEN** a client queries `sky://animation/schema` or `sky://particle/schema` and invokes `animation_clip`/`animation_graph` or `particle_system_edit`/`particle_emitter_edit_stage`
- **THEN** both schema resources reflect live registered types, presets, and safety budgets via `McpSchemaBuilder`, invalid graphs or cyclic sub-emitters fail before writing disk, valid edits preserve existing Asset UUIDs, and `sky://animation/runtime/world` and `sky://particle/runtime/world` expose live playback and GPU/CPU fallback telemetry
