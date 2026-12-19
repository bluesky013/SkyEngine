> Status (2026-12-15): **design**; owner: `add-engine-mcp-interface`. System-level architecture and contracts are specified in `docs/architecture/mcp-server-design.md` and this change; implementation has not started yet.

## Why

AI-assisted authoring, scene inspection, rendering visual QA, and automated editor testing currently have no structured, safe runtime protocol into a running SkyEngine2 instance (`SandboxEditor` or headless runner). Ad-hoc CLI flags or direct file editing bypass `CommandService` (undo/redo), `PropertyChangeNotifier` (UI sync), `AssetCookService` (async cook queue), and live viewport rendering, while exposing raw C++ internals directly over `stdio` is fragile against GUI/GPU stdout noise and editor restarts.

Introducing a dedicated, opt-in `mcp` capability separates backend-neutral MCP tool/resource registration (`engine/mcp`) from local IPC transport and host providers (`plugins/mcp`, `plugins/mcp/editor`) and an out-of-process thin MCP protocol bridge (`tools/sky_mcp`).

## What Changes

- **Add `engine/mcp` (`Mcp` static library + `McpTest`)**:
  - Define exception-free `McpErrorCode` / `McpPermissionTier` (with exclusive `END` sentinels), `McpToolDesc`, `McpResourceDesc`, `IMcpToolProvider`, `IMcpResourceProvider`, cross-DLL `McpRegistry : Singleton<McpRegistry>`, and `McpSchemaBuilder` (generating JSON Schema from `SerializationContext`).
- **Add `plugins/mcp` (opt-in, gated by `SKY_BUILD_MCP` default OFF and `SKY_DEVELOP`)**:
  - `McpServer.Static` + `McpModule`: local-only IPC server (Win32 owner-DACL Named Pipe / POSIX `0600` UDS) using JSON-Lines + RapidJSON, 256-bit session bearer token, permission-tier enforcement, bounded MPSC request queue, main-thread budgeted `Pump()`, and core providers (`SerializationContext`, `CommandShell`, `ScriptBackendRegistry`).
  - `McpEditor.Static` + `McpEditorModule` (under `plugins/mcp/editor`, gated by `SKY_BUILD_SANDBOX`): Editor providers bridging `EditorWorldContext`, `CommandService` (undoable transactions), `PropertyChangeNotifier`, `AssetCookService`, `AssetMutationService`, `EditorAssetCatalog`, `PlaySession`, `ViewportManager` (async `viewport_capture`), `LogService`, and `FrameProfilerModel`.
- **Add `tools/sky_mcp` thin MCP bridge**:
  - Out-of-process Python MCP bridge exposing standard MCP `stdio` (and optional Streamable HTTP), discovering active engine instances via `<project>/.sky/mcp-endpoint.json`, surviving editor restarts/rebuilds with automatic reconnect, and forwarding `resources/updated` notifications.

## Capabilities

### New Capabilities

- `mcp`: Opt-in Model Context Protocol engine interface, cross-DLL tool/resource registry, reflection-driven JSON Schema generation, authenticated local IPC host with main-thread safe-point execution, undoable editor providers, gated script execution, and out-of-process MCP bridge.

### Modified Capabilities

None.

## Impact

- **New design doc**: `docs/architecture/mcp-server-design.md`.
- **Planned code**: `engine/mcp`, `plugins/mcp/{core,runtime,editor,test}`, `tools/sky_mcp`, `cmake/options.cmake` (`SKY_BUILD_MCP`, default OFF), `plugins/plugins.json`.
- **Zero shipping impact**: `Core`, `Framework`, `Aurora`, and Shipping game builds never link MCP; `configs/modules_game.json` remains untouched.
- **Reused subsystems**: `SerializationContext`, `ScriptReflectionBridge`, `ScriptBackendRegistry`, `CommandShell`, `JsonLines`, `EditorCore` (`CommandService`, `PropertyChangeNotifier`), `EditorWorldContext`, `AssetCookService`, `AssetMutationService`, `PlaySession`, `ViewportManager`, `LogService`.
