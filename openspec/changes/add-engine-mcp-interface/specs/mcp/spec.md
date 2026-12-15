## ADDED Requirements

### Requirement: Engine MCP interface is transport-free and cross-DLL discoverable

The engine SHALL provide a static `Mcp` interface library under `engine/mcp` that links only `Framework` (and `Core`), SHALL NOT include or link any plugin, UI, render, or network library, and SHALL expose a process-wide `McpRegistry` backed by `Singleton<McpRegistry>` so modules and plugins can symmetrically register and unregister MCP tool and resource providers across DLL boundaries.

#### Scenario: Providers register and unregister symmetrically across DLLs

- **WHEN** a core provider module and an editor provider module register tools and resources into `McpRegistry` during `Init()`
- **THEN** `McpRegistry` SHALL expose all registered tools and resources uniformly, reject duplicate tool names, and remove each provider's entries upon `Shutdown()`

#### Scenario: Contiguous MCP enums use exclusive END sentinels

- **WHEN** external IPC input supplies an integer for `McpErrorCode` or `McpPermissionTier`
- **THEN** validation SHALL check against the exclusive `END` sentinel before casting and SHALL reject out-of-range values without overwriting existing caller output

### Requirement: Reflection metadata generates JSON Schema deterministically

`McpSchemaBuilder` SHALL convert registered `SerializationContext` `TypeNode` definitions (primitives, enums, nested structs, `Sequence`, `FixedArray`, `Optional`, `Associative`, and `CommonPropertyKey` range/asset metadata) into valid JSON Schema without per-type hand-written schema code, handling recursive type graphs safely.

#### Scenario: Reflected struct and enum emit accurate schema

- **WHEN** `McpSchemaBuilder` describes a registered struct containing numeric range properties, enums, and containers
- **THEN** the generated schema SHALL reflect exact primitive JSON types, enum names/values, range bounds, and container item schemas

### Requirement: In-process MCP host serves authenticated local-only IPC

When `SKY_BUILD_MCP` and `SKY_DEVELOP` are enabled, `plugins/mcp` SHALL expose a local-only JSON-Lines IPC endpoint (Windows Named Pipe restricted to the current user SID with remote clients rejected; POSIX `0600` Unix Domain Socket), SHALL require a per-session 256-bit bearer token published atomically in `<project>/.sky/mcp-endpoint.json`, SHALL enforce payload size and queue bounds, and SHALL be completely excluded from Shipping builds.

#### Scenario: Unauthorized or oversized IPC request is rejected on the IO thread

- **WHEN** a client sends an IPC request with a missing/invalid bearer token or a payload exceeding the configured limit
- **THEN** the IPC thread SHALL reject the request with `McpErrorCode::UNAUTHORIZED` or `McpErrorCode::INVALID_REQUEST` without enqueueing work onto the main thread

#### Scenario: Shipping build excludes MCP targets

- **WHEN** CMake configures with `SKY_BUILD_MCP=OFF` or `SKY_DEVELOP=OFF`
- **THEN** `plugins/mcp` targets SHALL NOT be built and game manifests SHALL NOT reference `McpModule`

### Requirement: MCP requests execute on main-thread safe points under permission tiers

Every accepted MCP request SHALL be checked against the active `McpPermissionTier` (`READ_ONLY`, `EDITOR_SAFE`, `ASSET_AND_CONSOLE`, `SCRIPT_EXEC`) and dispatched on the main thread inside a frame-budgeted `McpServer::Pump()` safe point, never mutating `World`, `EditorCore`, or `AssetDataBase` directly from the IPC thread.

#### Scenario: Disallowed tier is rejected before execution

- **WHEN** the host runs at `EDITOR_SAFE` tier and a client invokes a Tier 3 `script_eval` tool
- **THEN** the server SHALL reject the call with `McpErrorCode::FORBIDDEN_TIER` and SHALL NOT execute script code

#### Scenario: Shutdown cancels in-flight async requests cleanly

- **WHEN** `McpServer::Shutdown()` runs while async viewport-capture or cook requests are still pending
- **THEN** all pending requests SHALL complete with `McpErrorCode::CANCELLED`, the IPC thread SHALL join cleanly, and the endpoint file SHALL be removed

### Requirement: Editor MCP providers integrate with Undo, Cook, and PIE guards

When `McpEditorModule` is active, scene and property mutations SHALL execute through `CommandService` named transactions (`"MCP: <tool>"`) and bump `PropertyChangeNotifier`, asset cooks SHALL enqueue through `AssetCookService::RequestCook`, asset file mutations SHALL respect `AssetMutationService` writable-mount checks, and edit-world mutations SHALL be rejected when `EditorWorldContext::IsEditable()` is false (such as during Play-In-Editor).

#### Scenario: Property edit is undoable and auditable

- **WHEN** a client calls `component_set_property` on an editable actor component
- **THEN** the change SHALL apply through `CommandService`, advance `PropertyChangeNotifier`, record an audit entry in `LogService`, and revert cleanly on `CommandService::Undo()`

#### Scenario: Edit mutation during PIE is rejected safely

- **WHEN** `PlaySession` is in `Playing` or `Paused` state and a client attempts to mutate the edit world
- **THEN** the tool SHALL return `McpErrorCode::CONFLICT_STATE` without corrupting the edit world

### Requirement: Out-of-process thin MCP bridge preserves session continuity

`tools/sky_mcp` SHALL speak standard MCP JSON-RPC 2.0 over `stdio` (and optional Streamable HTTP), discover the active engine instance from `<project>/.sky/mcp-endpoint.json`, reconnect cleanly across engine restarts without dropping the client's MCP session, and forward engine `resources/updated` notifications.

#### Scenario: Bridge survives editor restart

- **WHEN** `SandboxEditor.exe` exits and restarts while an MCP client remains connected to `tools/sky_mcp`
- **THEN** the bridge SHALL stay alive, return an explicit offline error while the editor is stopped, and automatically re-authenticate against the new endpoint once the editor restarts
