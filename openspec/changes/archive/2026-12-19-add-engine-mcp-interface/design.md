## Context

SkyEngine2 already provides clean, toolkit-independent services for reflection (`SerializationContext`, `ScriptReflectionBridge`), scripting (`ScriptBackendRegistry` + `plugins/python`), console/CVar execution (`CommandShell`), and editor operations (`EditorWorldContext`, `CommandService`, `PropertyChangeNotifier`, `AssetCookService`, `AssetMutationService`, `PlaySession`, `ViewportManager`, `LogService`).

To expose these capabilities cleanly to MCP clients without violating `AGENTS.md` layering rules (no exceptions, no `dynamic_cast`, cross-DLL `Singleton<T>`, main-thread safe points, single compilation owner, no heavy network deps in engine core), MCP must be split cleanly into three layers. Full architectural diagrams, wire schemas, and tool catalogs live in `docs/architecture/mcp-server-design.md`.

## Goals / Non-Goals

**Goals**
- Keep `engine/mcp` strictly dependency-light (`Framework` only) so any module or plugin can register MCP tools/resources without linking transport or editor code.
- Use an out-of-process thin bridge (`tools/sky_mcp`) over local-only authenticated IPC (`Named Pipe` / `UDS` JSON-Lines) so stdout logs never corrupt MCP `stdio` and editor restarts do not drop client sessions.
- Enforce main-thread safe-point execution with per-frame time budgets, undoable `CommandService` transactions, async `AssetCookService::RequestCook`, and PIE edit guards.
- Auto-generate tool parameter JSON Schemas from `SerializationContext` (`McpSchemaBuilder`) and pair a concise ~15-tool core surface with an opt-in `script_eval` escape hatch via `ScriptBackendRegistry`.
- Exclude MCP completely from Shipping/Game builds (`SKY_BUILD_MCP` default OFF, requires `SKY_DEVELOP`).

**Non-Goals**
- Adding an embedded C++ HTTP/2 or TLS server library to the engine.
- Exposing remote unauthenticated TCP listeners (`0.0.0.0`).
- Bypassing `CommandService`, `AssetCookService`, or writable-mount guards.

## Decisions

### D1. Out-of-process thin MCP bridge + in-process local IPC host
`tools/sky_mcp` owns the external MCP protocol (`stdio` / optional Streamable HTTP) and discovers running host instances via `<project>/.sky/mcp-endpoint.json`. The C++ plugin (`plugins/mcp`) only serves a local-only JSON-Lines IPC endpoint (Windows Named Pipe with current-user DACL and `PIPE_REJECT_REMOTE_CLIENTS`; POSIX `0600` Unix Domain Socket) using existing RapidJSON and `JsonLines` utilities.

### D2. Cross-DLL `engine/mcp` registry with split core vs. editor providers
`McpRegistry` inherits `Singleton<McpRegistry>` in `engine/mcp`. `McpServer.Static` hosts transport, auth, queue, and editor-free providers (`SerializationContext`, `CommandShell`, `ScriptBackendRegistry`). `McpEditor.Static` / `McpEditorModule` registers editor providers (`EditorWorldContext`, `CommandService`, `AssetCookService`, `AssetMutationService`, `PlaySession`, `ViewportManager`, `LogService`, `FrameProfilerModel`), keeping headless hosts free of `EditorCore` dependencies.

### D3. Main-thread safe-point pump & async continuations
The IPC I/O thread performs only framing, constant-time bearer-token authentication, payload size checks (<= 4 MiB), permission-tier checks, and enqueueing into a bounded MPSC queue. `McpServer::Pump(budgetMs)` runs on the main thread safe point (after `LogService::Pump` and `AssetCookService::Drain`, before UI event dispatch). Async operations (GPU `viewport_capture` readback, `asset_cook` completion) return continuation tokens and complete on `ThreadRole::Main`, cancelling cleanly on `Shutdown()`.

### D4. Four-tier permission model & full Undo/Audit trail
`McpPermissionTier` (`READ_ONLY`, `EDITOR_SAFE`, `ASSET_AND_CONSOLE`, `SCRIPT_EXEC`, `END`) gates every tool before main-thread dispatch. Default editor tier is `EDITOR_SAFE`; `ASSET_AND_CONSOLE` and `SCRIPT_EXEC` require explicit user/CLI opt-in. Every Tier 1 edit runs inside `CommandService::BeginTransaction("MCP: <tool>")`, bumps `PropertyChangeNotifier`, and logs an audit entry in `LogService`.

### D5. Reflection-driven JSON Schema + Python escape hatch
`McpSchemaBuilder` generates JSON Schema Draft 2020-12 from `TypeNode` (`primitiveKind`, `OrderedEnumMap`, `ContainerInfo`, `CommonPropertyKey` range/asset hints) with cycle detection. Complex procedural or batch authoring delegates to opt-in `script_eval` routed via `ScriptBackendRegistry` instead of proliferating dozens of narrow bespoke tools.

## Risks / Trade-offs

- **[Two-process hop latency]** -> Local Named Pipe / UDS adds < 0.2 ms per round-trip, negligible compared to LLM latency, while providing restart resilience and zero C++ HTTP dependency bloat.
- **[Stale endpoint discovery files after crash]** -> `tools/sky_mcp` validates PID liveness and pipe connectability before treating an endpoint as active; `McpServer::Start()` atomically replaces stale files via `SaveAtomic`.
- **[Long-running `script_eval` stalling the main thread]** -> Tier 3 `script_eval` is disabled by default, requires explicit opt-in, and documents frame-budget expectations (future follow-up may support cooperative cancellation / `PyErr_SetInterrupt` on timeout).
- **[Async GPU readback during teardown]** -> Shutdown cancels all pending continuation tokens before renderer/world destruction so no callback dereferences freed resources.
