## ADDED Requirements

### Requirement: EditorCore exposes a cross-DLL host service registry for extensions and plugins

`EditorCore` SHALL provide a process-wide `EditorHostServiceRegistry` (`Singleton<EditorHostServiceRegistry>`) that remains toolkit- and render-agnostic, allowing `SandboxModule` to bind live `PlaySession`, `LogService`, `FrameProfilerModel`, camera resolver, scene save, async viewport capture callbacks, and active project-root notifications for optional plugins to consume without engine-to-plugin dependencies.

#### Scenario: SandboxModule binds and clears host services across editor lifecycle

- **WHEN** `SandboxModule` finishes opening a project and later shuts down
- **THEN** `EditorHostServiceRegistry` SHALL expose the bound services and notify project-root listeners on open, and SHALL clear services and reset project root on shutdown
