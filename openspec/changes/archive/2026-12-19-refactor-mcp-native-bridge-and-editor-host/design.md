## Context

`AGENTS.md` enforces strict bottom-up dependencies (`Core` -> `Framework` -> `EditorCore` / `engine/*` -> `plugins/*`), zero C++ exceptions / `dynamic_cast`, cross-DLL `Singleton<T>`, exclusive `END` enum sentinels, and single compilation ownership. MCP must work cleanly on developer machines and CI without requiring an external Python runtime.

## Decisions

### D1. Native C++ `SkyMcpBridge` backed by shared `McpIpc.Static`
Platform Named Pipe / UDS server and client implementations, PID liveness checks, and owner-private atomic endpoint file persistence live in `McpIpc.Static` (linking only `Mcp` and OS platform libraries). `tools/sky_mcp` builds `SkyMcpBridge.Static` + `SkyMcpBridge` executable + `SkyMcpBridgeTest` GTest target with zero Python dependency.

### D2. Unified JSON-RPC 2.0 over local IPC
After an authenticated `sky/auth` JSON-RPC handshake on each connection, `McpServer` speaks standard MCP JSON-RPC 2.0 directly. `SkyMcpBridge` handles offline `initialize`/`ping`, discovers endpoints from `<project>/.sky/mcp-endpoint.json`, reconnects across host restarts, forwards `notifications/resources/updated`, and rewrites only the JSON-RPC `id` on relayed responses.

### D3. Multimodal `McpContentBlock`
`McpToolResult` carries `std::vector<McpContentBlock>` (`TEXT`, `IMAGE`, `RESOURCE_LINK`, `END`). `viewport_capture` returns an `IMAGE` block (`mimeType: "image/png"`) alongside metadata text so multimodal MCP clients receive screenshots directly.

### D4. `EditorHostServiceRegistry` in `EditorCore` + `McpRegistry` host hooks
`EditorCore` owns `EditorHostServiceRegistry : Singleton<EditorHostServiceRegistry>`, bound by `SandboxModule` on project open and cleared on shutdown. `McpEditorModule` consumes `EditorHostServiceRegistry` and forwards project-root updates and resource-updated notifications to `McpServer` through `McpRegistry` hooks, maintaining zero coupling between `engine/sandbox` and `plugins/mcp`.

### D5. Main-thread secondary lookup, async timeout sweep, and backend-neutral `script_eval`
`QueuedRequest` stores only tool/resource identity and arguments; `McpServer::Pump()` resolves the current handler on the main thread and sweeps expired `AsyncPendingEntry` items with `McpErrorCode::TIMEOUT`. `CoreMcpProvider` avoids raw `[this]` captures via `std::weak_ptr<State>` and auto-selects an `EVAL_STRING` backend only when a single candidate is registered.
