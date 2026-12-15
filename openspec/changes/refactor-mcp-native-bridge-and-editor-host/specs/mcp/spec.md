## MODIFIED Requirements

### Requirement: Out-of-process thin MCP bridge preserves session continuity

`tools/sky_mcp` SHALL provide a native C++ `SkyMcpBridge` executable (with zero Python runtime dependency) sharing `McpIpc.Static` with `plugins/mcp`, SHALL speak standard MCP JSON-RPC 2.0 over `stdio`, SHALL discover the active engine instance from `<project>/.sky/mcp-endpoint.json`, SHALL authenticate via `sky/auth`, SHALL reconnect cleanly across engine restarts without dropping the client's MCP session, and SHALL forward engine `notifications/resources/updated` notifications and structured tool content blocks verbatim.

#### Scenario: Native C++ bridge survives editor restart and relays image content blocks

- **WHEN** `SandboxEditor` exits and restarts while an MCP client remains connected to `SkyMcpBridge`
- **THEN** `SkyMcpBridge` SHALL stay alive, return an explicit offline JSON-RPC error (`-32001`) while stopped, automatically re-authenticate against the new endpoint upon restart, and relay `image` and `text` content blocks without loss

### Requirement: MCP requests execute on main-thread safe points under permission tiers

Every accepted MCP request SHALL be checked against the active `McpPermissionTier`, re-resolved from `McpRegistry` on the main thread inside a frame-budgeted `McpServer::Pump()` safe point, enforce per-request async timeouts (`McpErrorCode::TIMEOUT`), and support `McpContentBlock` (`TEXT`, `IMAGE`, `RESOURCE_LINK` with exclusive `END` sentinel); `script_eval` SHALL resolve backends dynamically through `ScriptBackendRegistry` without hardcoding `"python"`.

#### Scenario: Hanging async tool times out cleanly during Pump

- **WHEN** an async MCP tool exceeds its `timeoutMs` budget without invoking its continuation
- **THEN** `McpServer::Pump()` SHALL complete the request with `McpErrorCode::TIMEOUT` and remove the pending entry

## ADDED Requirements

### Requirement: Editor MCP host integration obeys one-way engine-to-plugin boundaries

`McpEditorModule` SHALL consume editor services and project-root updates from `EditorCore`'s `EditorHostServiceRegistry` and forward project-root transitions to `McpServer` through `McpRegistry` hooks, without `engine/sandbox` including or linking any `plugins/mcp` target.

#### Scenario: Project open updates endpoint discovery file

- **WHEN** `SandboxModule` opens a project and publishes its directory to `EditorHostServiceRegistry`
- **THEN** `McpEditorModule` SHALL notify `McpServer` via `McpRegistry` to atomically publish `<project>/.sky/mcp-endpoint.json`
