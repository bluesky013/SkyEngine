# SkyEngine2 MCP (Model Context Protocol) System Architecture Design

> Status: **System Design (Updated 2026-12-15)**  
> Scope: Engine core contracts (`engine/mcp`), shared local IPC (`McpIpc.Static`), in-process host (`plugins/mcp`), editor provider integration (`plugins/mcp/editor` + `EditorCore::EditorHostServiceRegistry`), and native C++ out-of-process MCP bridge (`tools/sky_mcp` → `SkyMcpBridge`, zero Python dependency).

---

## 1. Design Goals & Non-Goals

### Goals
1. **First-class AI-assisted authoring & verification**: Allow external MCP clients (Antigravity, Claude, Cursor, CI agents) to inspect scenes, edit reflected component properties with full Undo/Redo, trigger asset cooking, capture viewport frames for visual verification, query engine logs/profiler stats, and run gated Python automation scripts.
2. **Strict module boundary compliance**: Follow SkyEngine2's `engine/<feature>` interface vs. `plugins/<backend>` implementation split. `Core`, `Framework`, `Aurora`, and Shipping game builds MUST NOT depend on MCP or any HTTP/WebSocket library.
3. **Resilient editor lifecycle**: Surviving `SandboxEditor.exe` restarts, rebuilds, and crashes without tearing down the client's MCP session; avoiding GUI/GPU stdout log corruption of JSON-RPC `stdio` frames.
4. **Main-thread safety & undoability**: Zero cross-thread mutation of `World`, `EditorCore`, `AssetDataBase`, or GPU resources; every editor mutation integrates with `CommandService` and `PropertyChangeNotifier`; cooks enqueue via `AssetCookService::RequestCook`.
5. **Single source of truth**: Reuse `SerializationContext`, `ScriptReflectionBridge`, `ScriptBackendRegistry`, `CommandShell`, `JsonLines`, `EditorWorldContext`, `AssetCookService`, `AssetMutationService`, `LogService`, and `ViewportManager`.

### Non-Goals
- Embedding a full HTTP/2 / TLS / OAuth server inside the C++ engine runtime.
- Shipping MCP in release/shipping game builds (strictly gated by `SKY_BUILD_MCP` + `SKY_DEVELOP`).
- Creating a separate parallel reflection, serialization, or undo system for AI tools.
- Exposing unauthenticated remote network control (`0.0.0.0`) by default.

---

## 2. End-to-End System Topology

```mermaid
flowchart TB
    Client["MCP Client (Antigravity / Claude / Cursor / CI)"]

    subgraph Bridge["Out-of-Process Native C++ MCP Bridge (tools/sky_mcp -> SkyMcpBridge)"]
        McpProto["MCP Protocol Layer (stdio JSON-RPC 2.0, zero Python dependency)"]
        Discovery["Endpoint Discovery & Reconnect (.sky/mcp-endpoint.json)"]
        IpcClient["Shared McpIpc.Static Client (Named Pipe / Unix Domain Socket)"]
        McpProto --> Discovery --> IpcClient
    end

    subgraph Host["SkyEngine Host Process (SandboxEditor / Headless Runner)"]
        subgraph PluginMcp["plugins/mcp (SKY_BUILD_MCP && SKY_DEVELOP)"]
            IpcThread["IPC I/O Thread (Named Pipe / UDS, JSON-Lines + RapidJSON)"]
            AuthGate["Session Token + Permission Tier + Schema/Size Guard"]
            ReqQueue["Bounded MPSC Request Queue"]
            Pump["Main-Thread Pump (Frame Safe Point, Budgeted)"]
            IpcThread --> AuthGate --> ReqQueue --> Pump
        end

        subgraph EngineMcp["engine/mcp (STATIC, Core + Framework only)"]
            Registry["McpRegistry (Singleton<McpRegistry>)"]
            Contracts["IMcpToolProvider / IMcpResourceProvider / McpSchema"]
        end

        subgraph Providers["Domain Providers (Zero Circular Coupling)"]
            CoreProv["Core Providers: Reflection, Console/CVar, Script(Python)"]
            EditorProv["Editor Providers (plugins/mcp/editor): World, CommandService, AssetCook, Viewport, Log, PIE"]
        end

        Pump --> Registry
        Registry --> CoreProv
        Registry --> EditorProv
    end

    Client <-->|"MCP JSON-RPC 2.0"| McpProto
    IpcClient <-->|"Local JSON-Lines IPC + Bearer Token"| IpcThread
```

### Why "Out-of-Process Thin Bridge + In-Process Local IPC" (not direct Editor `stdio`)?

| Dimension | Direct `SandboxEditor --mcp-stdio` | Out-of-Process Bridge (`tools/sky_mcp`) + Local IPC |
|---|---|---|
| **stdout cleanliness** | Fragile: Vulkan validation layers, GPU drivers, CRT, or `printf` corrupt JSON-RPC frames | Immune: Bridge owns `stdio` exclusively; engine logs go to `LogService` / `--console` |
| **Rebuild / Restart survival** | Killing `SandboxEditor.exe` (required on Windows before rebuild) breaks MCP connection | Bridge stays alive, reports `engine_offline`, auto-reconnects when editor restarts, or launches headless editor on demand |
| **C++ dependencies** | Would need C++ HTTP/SSE server for Streamable HTTP | Zero external runtime deps (no Python/Node): `SkyMcpBridge` and `McpServer` share `McpIpc.Static` (OS Named Pipe / UDS + RapidJSON) and speak JSON-RPC 2.0 directly |
| **Multi-host support** | Tied to one binary | Same C++ IPC host works inside `SandboxEditor`, headless `SandboxEditor --frames`, or test harnesses |

---

## 3. Module Layering & CMake Ownership

Strictly obeys `AGENTS.md` dependency rules (bottom-up: `Core` -> `Framework` -> `engine/mcp` / `engine/script` -> `plugins/mcp` -> `plugins/mcp/editor`):

```text
engine/mcp/                              # Target: Mcp (STATIC) + McpTest
  CMakeLists.txt                         # LINK_LIBS: Framework
  include/mcp/
    McpStatus.h                          # McpErrorCode (with END), McpPermissionTier (with END), McpDiagnostic
    McpTypes.h                           # McpToolDesc, McpResourceDesc, McpContentBlock, McpCallContext
    IMcpProvider.h                       # IMcpToolProvider, IMcpResourceProvider
    McpRegistry.h                        # Singleton<McpRegistry> (cross-DLL via Environment)
    McpSchemaBuilder.h                   # SerializationContext TypeNode -> JSON Schema generator
  src/
    McpRegistry.cpp
    McpSchemaBuilder.cpp
  test/
    McpCoreTest.cpp

plugins/mcp/                             # Gated by SKY_BUILD_MCP (default OFF) && SKY_DEVELOP
  CMakeLists.txt
  plugin.json
  include/
    mcp_ipc/McpIpc.h                     # Shared client/server IPC, PID check, atomic private endpoint file
    mcp_server/McpServer.h               # Start/Stop/Pump, UpdateProjectRoot, bounded queue, timeouts
    mcp_server/McpServerConfig.h
  ipc/                                   # Target: McpIpc.Static (STATIC, PIC ON; links Mcp + OS libs)
    McpIpcEndpoint.cpp
  platform/
    windows/Win32PipeTransport.cpp       # Owner-DACL Named Pipe server + client + owner-DACL file write
    posix/PosixUdsTransport.cpp          # 0600 AF_UNIX UDS server + client + 0600 atomic file write
  src/                                   # Target: McpServer.Static (links McpIpc.Static, Mcp, Script, Framework)
    McpServer.cpp                        # JSON-RPC 2.0 + sky/auth, main-thread secondary lookup, timeout sweep
    CoreMcpProvider.cpp                  # Reflection, CommandShell/CVar, backend-neutral ScriptBackendRegistry
  McpModule.cpp                          # Target: McpModule (sky_add_module)
  editor/                                # Target: McpEditor.Static + McpEditorModule (links EditorCore, Mcp, Script)
    src/McpEditorProvider.cpp            # Consumes EditorCore::EditorHostServiceRegistry (zero engine->plugin dep)
    McpEditorModule.cpp
    test/McpEditorTest.cpp
  test/
    McpServerTest.cpp                    # Links McpServer.Static + McpIpc.Static

tools/sky_mcp/                           # Native C++ MCP stdio Bridge (zero Python dependency)
  CMakeLists.txt                         # Targets: SkyMcpBridge.Static, SkyMcpBridge, SkyMcpBridgeTest
  SkyMcpBridge.h / SkyMcpBridge.cpp      # Connects via McpIpc.Static, auto-reconnect, verbatim JSON-RPC 2.0 relay
  main.cpp
  test/SkyMcpBridgeTest.cpp              # Live IPC reconnect, notifications, and image content block tests
```

Key architectural invariants:
- `engine/mcp` has **zero** UI, render, transport, or plugin dependencies.
- Cross-DLL shared state (`McpRegistry`) inherits `sky::Singleton<McpRegistry>` (no per-DLL `static` singletons).
- Any feature plugin (`plugins/jolt`, `plugins/recast`, `engine/weather/editor`, etc.) may optionally register domain-specific MCP tools into `McpRegistry` in `Init()` and unregister symmetrically in `Shutdown()`.
- `McpModule` and `McpEditorModule` are excluded from `configs/modules_game.json` and stripped whenever `SKY_BUILD_MCP=OFF` or shipping builds are configured.

---

## 4. Threading, Frame Safe-Point & Async Continuation Model

SkyEngine's editor and world subsystems have strict main-thread ownership (`EditorWorldContext`, `CommandService`, `AssetCookService::Drain`, `LogService::Pump`, `World::Tick`). The MCP host enforces a strict two-phase execution boundary:

```mermaid
sequenceDiagram
    participant Bridge as tools/sky_mcp
    participant IO as MCP IPC I/O Thread
    participant Queue as Bounded MPSC Queue
    participant Main as Main Thread (Editor/App Tick)
    participant GPU as Async Service (Cook / Viewport Readback)

    Bridge->>IO: JSON-Line Request (id, token, method, params)
    IO->>IO: Validate token, payload size (<=4MB), JSON syntax, permission tier
    alt Invalid / Unauthorized / Queue Full
        IO-->>Bridge: Immediate Error Response (no main-thread touch)
    else Accepted
        IO->>Queue: Push McpPendingCall (with response callback)
    end

    Note over Main: Frame Safe Point (after LogService::Pump & AssetCookService::Drain, before UI input dispatch)
    Main->>Queue: Pop calls within per-frame time budget (e.g. 4 ms)
    alt Synchronous Tool (query / property edit / console)
        Main->>Main: Execute via McpRegistry (CommandService transaction if mutating)
        Main->>IO: Post McpResponse to IPC outbound queue
        IO-->>Bridge: JSON-Line Response
    else Async Tool (viewport_capture / cook_and_wait)
        Main->>GPU: Enqueue readback or subscribe completion token
        Main-->>Main: Return immediately (never stall frame)
        GPU-->>Main: Completion arrives on ThreadRole::Main
        Main->>IO: Post McpResponse (or CANCELLED on shutdown)
        IO-->>Bridge: JSON-Line Response
    end
```

### Critical Threading & Lifecycle Invariants
1. **No blocking the main thread on network/IPC**: `McpServer::Pump(budgetMs)` drains only ready requests up to a frame budget (default 4 ms) so heavy agent bursts never freeze editor interactivity.
2. **No synchronous cook or UI rebuild inside input events**: Asset builds strictly call `AssetCookService::RequestCook(uuid)` (which drains on the main-thread tick).
3. **Play-In-Editor (PIE) edit guard**: When `PlaySession::GetState() != PlayState::Editing`, mutations targeting the edit world check `EditorWorldContext::Get()->IsEditable()` and fail explicitly with `McpErrorCode::CONFLICT_STATE` unless the caller explicitly targets the PIE runtime world (read-only by default).
4. **Deterministic teardown**: On `McpModule::Shutdown()`, the IPC listener stops accepting new connections, all pending/in-flight async continuations complete immediately with `McpErrorCode::CANCELLED`, the IPC thread joins cleanly, and `<project>/.sky/mcp-endpoint.json` is deleted.

---

## 5. Local IPC Wire Protocol & Discovery

### Endpoint Discovery (`<project>/.sky/mcp-endpoint.json`)
Written atomically (via `SaveAtomic`) when `McpServer::Start()` binds its local endpoint:

```json
{
  "protocolVersion": 1,
  "transport": "named_pipe",
  "endpoint": "\\\\.\\pipe\\skyengine-mcp-18420-1",
  "token": "<64-hex-char CSPRNG token>",
  "pid": 18420,
  "hostApp": "SandboxEditor",
  "maxTier": "EDITOR_SAFE"
}
```

- On startup or reconnect, `SkyMcpBridge` loads the file via `McpIpc.Static`, verifies `protocolVersion == 1` and PID liveness, and authenticates with a single `sky/auth` JSON-RPC frame before relaying standard MCP JSON-RPC 2.0 traffic.
- When `SandboxModule` opens or switches projects from the Hub, `EditorHostServiceRegistry::SetProjectRoot` notifies `McpEditorModule` -> `McpRegistry` -> `McpServer::UpdateProjectRoot` to atomically republish `<project>/.sky/mcp-endpoint.json`.

### Local IPC Framing (Unified JSON-RPC 2.0 JSON-Lines)
Every message is a single newline-delimited UTF-8 JSON-RPC 2.0 object:

**Handshake (first frame per connection)**:
```json
{
  "jsonrpc": "2.0",
  "id": 1,
  "method": "sky/auth",
  "params": { "protocolVersion": 1, "token": "<session-token>", "clientName": "sky-engine-mcp" }
}
```

**Request (standard MCP JSON-RPC 2.0)**:
```json
{
  "jsonrpc": "2.0",
  "id": 42,
  "method": "tools/call",
  "params": {
    "name": "component_set_property",
    "arguments": {
      "actorUuid": "8c3f...",
      "componentType": "TransformComponent",
      "property": "translation.x",
      "value": 1.0
    }
  }
}
```

**Response (supports `text`, `image`, and `resource_link` content blocks)**:
```json
{
  "jsonrpc": "2.0",
  "id": 42,
  "result": {
    "content": [
      { "type": "text", "text": "{\"revision\": 18}" }
    ],
    "structuredContent": { "revision": 18 },
    "isError": false
  }
}
```

**Push Notification (Engine -> Bridge -> MCP Client)**:
```json
{
  "jsonrpc": "2.0",
  "method": "notifications/resources/updated",
  "params": { "uri": "sky://world/hierarchy" }
}
```

---

## 6. MCP Capability Surface (Resources, Tools, Schema, Subscriptions)

Design philosophy: **Small, orthogonal, reflection-driven toolset (~15 tools) + optional Python escape hatch**, rather than 100 brittle per-feature tools.

### 6.1 Resources (`sky://...` Read-Only Context)

| URI Pattern | Backing Engine Service | Output |
|---|---|---|
| `sky://engine/status` | `McpServer`, `PlaySession`, `ScriptBackendRegistry`, `FrameProfilerModel` | JSON: host kind, project, play state, FPS/frame time, active script backends, permission tier |
| `sky://world/hierarchy` | `EditorWorldContext::GetWorld()` | JSON: actor UUIDs, names, parent/child links, component type list |
| `sky://world/actor/{uuid}` | `World::GetActorByUuid` + `SerializationContext` | JSON: full reflected component snapshots via `JsonOutputArchive` |
| `sky://reflection/types` | `SerializationContext::GetAllTypes()` | JSON: all registered type names & categories |
| `sky://reflection/type/{name}` | `McpSchemaBuilder` (`TypeNode`) | JSON Schema: members, enums, ranges (`CommonPropertyKey`), functions |
| `sky://assets/catalog` | `EditorAssetCatalog` | JSON: asset UUIDs, display paths, asset types, cook status |
| `sky://logs/recent` | `LogService::GetVisibleEntries()` | JSON: recent bounded log entries (filterable by level/tag) |
| `sky://viewport/{id}/frame` | `ViewportManager` + `EditorRenderer` readback | `image/png` (base64) for multimodal visual inspection & regression checks |

### 6.2 Tools (Tiered by Permission Level)

| Tier | Tool Name | Backing Engine Service | Notes |
|---|---|---|---|
| **Tier 0: `READ_ONLY`** | `world_query_actors` | `EditorWorldContext` | Filter by name regex, component type, or parent UUID; supports pagination |
| `READ_ONLY` | `component_get_property` | `ScriptReflectionBridge::GetMember` + `JsonOutputArchive` | Supports nested dot paths (`nested.weight`) |
| `READ_ONLY` | `asset_search` | `EditorAssetCatalog` | Search by path glob, type, or UUID |
| `READ_ONLY` | `reflection_describe` | `McpSchemaBuilder` | Returns exact JSON Schema for any reflected C++ type |
| `READ_ONLY` | `logs_query` | `LogService` | Filter by level (`ERROR`/`WARNING`), tag, substring, tail N |
| `READ_ONLY` | `profiler_snapshot` | `FrameProfilerModel` | CPU/GPU pass timings and frame stats |
| `READ_ONLY` | `viewport_capture` | `ViewportManager` + `EditorRenderer` | Async GPU readback -> PNG content block (ideal for visual diff / rendering QA) |
| **Tier 1: `EDITOR_SAFE`** | `actor_create` / `actor_delete` | `EditorActorCreation` + `CommandService` | Wrapped in named undo transaction (`"MCP: actor_create"`) |
| `EDITOR_SAFE` | `component_set_property` | `ScriptReflectionBridge` + `PropertyEditCommand` + `CommandService` | Validates type/range before commit; bumps `PropertyChangeNotifier`; 100% undoable |
| `EDITOR_SAFE` | `editor_undo` / `editor_redo` | `CommandService::RequestUndo` / `RequestRedo` | Lets agent roll back its own mistakes cleanly |
| `EDITOR_SAFE` | `world_save` | `DocumentService` / `SceneDocument` | Persists dirty scene document atomically |
| `EDITOR_SAFE` | `viewport_set_camera` | `ViewportManager` / `EditorCamera` | Positions camera for deterministic screenshots |
| `EDITOR_SAFE` | `pie_control` | `PlaySession` (`Play`/`Pause`/`Stop`) | Drives Play-In-Editor verification |
| **Tier 2: `ASSET_AND_CONSOLE`** | `asset_cook` | `AssetCookService::RequestCook` / `RequestCookAll` | Async queue; optionally awaits `OnAssetBuildFinished` |
| `ASSET_AND_CONSOLE` | `asset_mutate` | `AssetMutationService` (`Import`/`Move`/`Duplicate`/`Delete`) | Enforces writable-mount check automatically |
| `ASSET_AND_CONSOLE` | `console_exec` | `CommandShell::Execute` | Runs registered console commands / CVar get & set (denylisted dangerous commands blocked) |
| **Tier 3: `SCRIPT_EXEC`** | `script_eval` | `ScriptBackendRegistry::Find(languageId)` | Opt-in escape hatch (e.g., `"python"`): runs batch procedural placement/inspection with timeout and full `ScriptDiagnostic` traceback |

### 6.3 Automatic JSON Schema Generation (`McpSchemaBuilder`)
`SerializationContext` already stores `TypeNode` members, `StaticTypeInfo::primitiveKind`, `OrderedEnumMap`, `ContainerInfo`, and `CommonPropertyKey` (`RANGE_MIN`, `RANGE_MAX`, `LABEL`, `ASSET_TYPE`). `McpSchemaBuilder` maps these deterministically to JSON Schema Draft 2020-12:
- `PrimitiveKind::BOOL` -> `{"type": "boolean"}`
- Signed/unsigned integers -> `{"type": "integer", "minimum": ..., "maximum": ...}` (intersected with `RANGE_MIN`/`RANGE_MAX` when present)
- `FLOAT`/`DOUBLE` -> `{"type": "number"}`
- `std::string` -> `{"type": "string"}` (annotated with `x-sky-asset-type` if `ASSET_TYPE` is set)
- Enums -> `{"oneOf": [{"enum": [...names...]}, {"type": "integer"}]}`
- `Sequence` / `FixedArray` -> `{"type": "array", "items": ..., "minItems/maxItems": N}`
- `Associative` -> `{"type": "object", "additionalProperties": ...}`
- `Optional` -> `{"anyOf": [<inner>, {"type": "null"}]}`
- Nested `TypeNode` -> `{"type": "object", "properties": {...}}` with visited-type cycle guard (`$ref`).

---

## 7. Security, Auditability & Resource Guards

1. **Local-only transport**:
   - Windows: Named Pipe created with a restrictive DACL granting access **only to the current user SID** (rejecting network clients via `PIPE_REJECT_REMOTE_CLIENTS`).
   - macOS/Linux: Unix Domain Socket in user-private runtime dir with mode `0600`.
   - No TCP port is opened by the C++ engine process. If a remote Streamable HTTP endpoint is ever needed, it is opted in explicitly on `tools/sky_mcp` with explicit host/TLS/auth config.
2. **Per-session bearer token**: 256-bit CSPRNG hex token generated on `McpServer::Start()`, stored in `<project>/.sky/mcp-endpoint.json` (gitignored), validated in constant time on every IPC request.
3. **Explicit permission tiers** (`McpPermissionTier` enum with `END` sentinel):
   - Default for `SandboxEditor`: `EDITOR_SAFE` (Tier 0 + Tier 1 enabled; `ASSET_AND_CONSOLE` and `SCRIPT_EXEC` require explicit opt-in via Editor Preferences or CLI `--mcp-tier=script_exec`).
   - Default for headless CI verification: configurable per launch (`--mcp-tier=read_only` or `--mcp-tier=editor_safe`).
4. **Full Undo & Audit Trail**:
   - Every Tier 1 mutation opens a `CommandService::BeginTransaction("MCP: <tool>")`, enabling one-click `Ctrl+Z` rollback by the human developer.
   - Every tool invocation logs `[MCP] id=... tool=... tier=... ok=... durationMs=...` to `LogService`.
5. **DoS / Stability Guards**:
   - Max request payload: 4 MiB; max response payload: 16 MiB (large screenshots/blobs can also write to a scratch file path and return a resource URI).
   - Bounded pending queue (default 64 requests; excess rejected immediately with `McpErrorCode::BUSY`).
   - Per-request timeout (default 10 s, max 60 s) and per-frame main-thread budget (4 ms).
6. **Compile-time Shipping exclusion**:
   - `SKY_BUILD_MCP` defaults to `OFF` and is forcibly disabled when `NOT SKY_DEVELOP`. Zero MCP symbols enter game shipping binaries.

---

## 8. Error Handling & Shutdown Contracts

Aligned with `AGENTS.md` (zero `throw`, zero `try/catch`, zero `dynamic_cast`):
- `enum class McpErrorCode : uint8_t { OK = 0, INVALID_REQUEST, UNAUTHORIZED, FORBIDDEN_TIER, TOOL_NOT_FOUND, RESOURCE_NOT_FOUND, INVALID_PARAMS, CONFLICT_STATE, TIMEOUT, BUSY, CANCELLED, INTERNAL_ERROR, END };`
- JSON-RPC / MCP error codes map deterministically from `McpErrorCode` (`INVALID_PARAMS` -> `-32602`, `TOOL_NOT_FOUND` -> `-32601`, `INTERNAL_ERROR` -> `-32603`, domain errors -> structured `isError: true` tool result with `code` + `message` + `traceback`).
- Every async tool request holds a weak/token completion handle; `McpServer::Shutdown()` cancels all unfinished tokens and drains the outbound queue before joining the IPC thread, ensuring zero UAF on renderer/world teardown.

---

## 9. Phased Implementation & Verification Roadmap

| Phase | Deliverables | Verification |
|---|---|---|
| **Phase 1: Core & Headless IPC** | `engine/mcp` (`Mcp`, `McpSchemaBuilder`, `McpRegistry`), `plugins/mcp/core` (`McpServer.Static`, Win32 Named Pipe + POSIX UDS, JSON-Lines framing, token auth, Tier 0/2/3 core providers: Reflection, `CommandShell`, `ScriptBackendRegistry`), `McpModule` | `McpCoreTest`, `McpServerTest` (mock pipe client, auth rejection, tier enforcement, schema generation, Python `script_eval` round-trip), `CMakeSourceOwnership` |
| **Phase 2: Editor Providers** | `plugins/mcp/editor` (`McpEditor.Static`, `McpEditorModule`): `EditorWorldContext`, undoable `CommandService` actor/property edits, `AssetCookService` / `AssetMutationService`, `LogService`, `PlaySession`, `ViewportManager` + async `viewport_capture` PNG readback | `McpEditorTest` (undo/redo stack verification, PIE conflict guard, async cook completion, main-thread safe-point pump) |
| **Phase 3: Thin MCP Bridge (`tools/sky_mcp`)** | Python `stdio` (and optional Streamable HTTP) MCP bridge with `.sky/mcp-endpoint.json` discovery, auto-reconnect, `resources/updated` notifications, and optional headless `SandboxEditor` launcher | `test_sky_mcp_bridge.py` + live end-to-end smoke test from Antigravity / Claude MCP client against running `SandboxEditor.exe` |
| **Phase 4: Visual QA & Domain Extensions** | Optional tool providers from Weather / Navigation / Aurora shader diagnostics; deterministic camera + screenshot visual-regression workflows for CI agents | Headless `--frames` + `viewport_capture` regression suite |
