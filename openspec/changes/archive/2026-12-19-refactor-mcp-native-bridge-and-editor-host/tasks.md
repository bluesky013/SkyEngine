## Tasks

- [x] Add `McpContentKind` / `McpContentBlock` / `McpToolResult::OkImage` and `McpRegistry` host notification/project-root hooks in `engine/mcp`.
- [x] Extract `McpIpc.Static` with cross-platform Win32 Named Pipe & POSIX UDS server/client, PID liveness, and owner-private atomic endpoint file I/O.
- [x] Unify `McpServer` onto JSON-RPC 2.0 (`sky/auth` + standard MCP methods), add main-thread handler re-lookup, async request timeout sweeping, `UpdateProjectRoot`, and backend-neutral `script_eval`.
- [x] Replace `tools/sky_mcp/sky_mcp_bridge.py` with native C++ `SkyMcpBridge` (`SkyMcpBridge.Static`, `SkyMcpBridge`, `SkyMcpBridgeTest`).
- [x] Add `EditorHostServiceRegistry` to `EditorCore`, wire `SandboxModule` (including base64 PNG readback and project root updates), update `McpEditorProvider`/`McpEditorModule`, and register `McpModule`/`McpEditorModule` in `configs/modules_editor.json`.
- [x] Update `docs/architecture/mcp-server-design.md` and run `McpTest`, `McpServerTest`, `McpEditorTest`, `SkyMcpBridgeTest`, `EditorCoreTest`, and `CMakeSourceOwnership`.
