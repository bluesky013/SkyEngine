## 1. Phase 1 -- `engine/mcp` core contracts and local IPC host (delivered)

- [x] 1.1 Create `engine/mcp` (`Mcp` static library + `McpTest`) linking only `Framework`, implementing `McpStatus.h`, `McpTypes.h`, `IMcpProvider.h`, `McpRegistry` (`Singleton<McpRegistry>`), and `McpSchemaBuilder`.
- [x] 1.2 Add `SKY_BUILD_MCP` option (default OFF, gated by `SKY_DEVELOP`) and `plugins/mcp` (`McpServer.Static`, `McpModule`, `McpServerTest`) with Win32 owner-DACL Named Pipe and POSIX `0600` UDS transports.
- [x] 1.3 Implement JSON-Lines IPC framing, 256-bit bearer-token auth, atomic `.sky/mcp-endpoint.json` publication/cleanup, bounded MPSC queue, permission-tier gating, and budgeted main-thread `McpServer::Pump()`.
- [x] 1.4 Implement core editor-free providers: `sky://reflection/*`, `reflection_describe`, `console_exec` / CVar lookup (`CommandShell`), and Tier 3 opt-in `script_eval` (`ScriptBackendRegistry`).
- [x] 1.5 Add `McpCoreTest` (`McpTest`, `3/3` passed) and `McpServerTest` (`3/3` passed) covering schema generation, auth/tier/size rejection, queue backpressure, cancellation on shutdown, and `CMakeSourceOwnership` (`26/26` passed).

## 2. Phase 2 -- `plugins/mcp/editor` providers (delivered)

- [x] 2.1 Create `McpEditor.Static` and `McpEditorModule` (gated by `SKY_BUILD_SANDBOX OR SKY_BUILD_TEST`, linking `EditorCore` only) with cross-DLL `McpEditorHostBridge` registering editor resources and tools symmetrically into `McpRegistry`.
- [x] 2.2 Implement `world_query_actors`, `sky://world/hierarchy`, `sky://world/actor/{uuid}`, `sky://editor/state`, `actor_create`/`actor_delete`, `component_get_property`/`component_set_property` (via `ScriptReflectionBridge` + `CommandService` transactions + `PropertyChangeNotifier`), `editor_undo`/`editor_redo`, and `world_save`.
- [x] 2.3 Implement `asset_search`, `asset_cook` (`AssetCookService::RequestCook`), `asset_mutate` (`AssetMutationService`), `logs_query` (`LogService`), `profiler_snapshot` (`FrameProfilerModel`), and `pie_control` (`PlaySession`) with PIE edit-world guards.
- [x] 2.4 Implement `viewport_set_camera` and async `viewport_capture` (`McpEditorHostBridge`) with weak-ptr tracked cancellation (`McpErrorCode::CANCELLED`) on teardown.
- [x] 2.5 Add `McpEditorTest` (`4/4` passed) covering undoable edits (including containers and stale-world undo safety), PIE conflict rejection, writable-mount asset guard, profiler/camera, async capture cancellation, and `[McpAudit]` logging.

## 3. Phase 3 -- Out-of-process thin MCP bridge (`tools/sky_mcp`, core delivered; SandboxEditor host wiring & live smoke remaining)

- [x] 3.1 Implement `tools/sky_mcp/sky_mcp_bridge.py` (`stdio`, pure stdlib Python 3.10+) with `.sky/mcp-endpoint.json` discovery, stale-PID detection, overlapped Win32 Named Pipe / POSIX UDS auto-reconnect, and `resources/updated` forwarding.
- [x] 3.2 Add unit/contract tests (`tools/sky_mcp/test_sky_mcp_bridge.py`, `SkyMcpBridgeTest` passed) covering initialize, offline errors, tools/resources round-trips, and reconnect across host restarts.
- [ ] 3.3 Wire `McpEditorHostBridge` + `McpServer::Pump` into `SandboxModule` and run end-to-end smoke verification against a live `SandboxEditor.exe` instance.
