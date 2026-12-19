> Status (2026-12-15): **implemented**; owner: `refactor-mcp-native-bridge-and-editor-host`.

## Why

The initial MCP delivery (`add-engine-mcp-interface`) had three structural gaps:
1. Its out-of-process `stdio` bridge (`tools/sky_mcp/sky_mcp_bridge.py`) required Python 3.10+ and ~240 lines of `ctypes` Win32 overlapped Named Pipe glue while duplicating protocol routing between MCP JSON-RPC 2.0 and a bespoke IPC envelope.
2. `McpEditorHostBridge` lived inside `plugins/mcp/editor`, violating `AGENTS.md` (`engine/*` MUST NOT include or link plugins) and preventing `SandboxModule` from wiring live editor services (`PlaySession`, `LogService`, `FrameProfilerModel`, `EditorCamera`, scene save, viewport readback, project root transitions).
3. `McpToolResult` lacked structured `McpContentBlock` support (preventing `viewport_capture` from emitting standard MCP `image` blocks), `McpServer` lacked per-request async timeout enforcement and main-thread secondary lookup safety, and `script_eval` hardcoded `"python"` as its default language.

## What Changes

- **Remove Python dependency from MCP**: Extract `McpIpc.Static` (Win32 owner-DACL Named Pipe + POSIX `0600` UDS server & client + owner-private endpoint discovery files) and replace `tools/sky_mcp/sky_mcp_bridge.py` with the native C++ CLI `SkyMcpBridge` (`tools/sky_mcp/`) and GTest suite `SkyMcpBridgeTest`.
- **Unify local IPC on JSON-RPC 2.0**: Use a single `sky/auth` JSON-RPC handshake followed by standard MCP JSON-RPC 2.0 requests (`ping`, `tools/list`, `tools/call`, `resources/list`, `resources/templates/list`, `resources/read`) and `notifications/resources/updated` pushes so `SkyMcpBridge` relays payloads verbatim with zero field loss.
- **Add `McpContentBlock` (`TEXT`, `IMAGE`, `RESOURCE_LINK`, `END`)**: Upgrade `McpToolResult` and `viewport_capture` to emit standard MCP `image` blocks (`image/png` base64) plus metadata blocks.
- **Move editor host services to `EditorCore`**: Add `EditorHostServiceRegistry` (`Singleton<EditorHostServiceRegistry>`) inside `engine/sandbox/core`, wire `SandboxModule` (including `EncodeScreenshotPngBase64` readback and project root lifecycle notifications), consume it from `plugins/mcp/editor`, and register `McpModule` / `McpEditorModule` in `configs/modules_editor.json` under `SKY_BUILD_MCP`.
- **Harden `McpServer` & `CoreMcpProvider`**: Re-resolve handlers on the main thread during `Pump()`, sweep expired async requests with `McpErrorCode::TIMEOUT`, support dynamic `UpdateProjectRoot()` via `McpRegistry` hooks, remove raw `[this]` captures in `CoreMcpProvider`, and make `script_eval` backend-neutral without hardcoding `"python"`.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `mcp`: Native C++ `SkyMcpBridge` replacing Python bridge, unified JSON-RPC 2.0 local IPC, `McpContentBlock` multimodal image support, C++ async timeout sweeping, dynamic project-root endpoint publishing, and backend-neutral `script_eval`.
- `editor-core`: Add cross-DLL `EditorHostServiceRegistry` so `SandboxModule` publishes editor host services and project-root transitions for plugins without engine-to-plugin coupling.

## Impact

- **Removed**: `tools/sky_mcp/sky_mcp_bridge.py`, `tools/sky_mcp/test_sky_mcp_bridge.py`, `plugins/mcp/src/IMcpTransport.h`, plugin-side `McpEditorHostBridge`.
- **Added**: `plugins/mcp/include/mcp_ipc/McpIpc.h`, `plugins/mcp/ipc/McpIpcEndpoint.cpp`, `tools/sky_mcp/{CMakeLists.txt,SkyMcpBridge.h,SkyMcpBridge.cpp,main.cpp,test/SkyMcpBridgeTest.cpp}`, `engine/sandbox/core/{include/editor/core/extension/EditorHostServices.h,src/extension/EditorHostServices.cpp}`.
- **Updated**: `engine/mcp`, `plugins/mcp`, `plugins/mcp/editor`, `engine/sandbox/module`, `configs/modules_editor.json`, `docs/architecture/mcp-server-design.md`.
