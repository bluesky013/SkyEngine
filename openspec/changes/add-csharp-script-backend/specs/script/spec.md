## ADDED Requirements

### Requirement: Managed C# Mono backend supports isolated assembly domains and hot reload

When the optional `plugins/script-csharp` backend is enabled (`SKY_BUILD_CSHARP`), it SHALL register as `"csharp"` (`ScriptExecutionModel::JIT_MANAGED`) in `ScriptBackendRegistry`, bind `SkyScriptHostApiV1` into the managed bridge assembly, load user gameplay assemblies into a reloadable child `MonoDomain` from shadow-copied binaries, and release all `MonoGCHandle` references before domain unload or runtime shutdown.

#### Scenario: User assembly reloads without locking files on Windows

- **WHEN** a managed gameplay assembly is rebuilt and `ReloadModule` is invoked on the main thread safe point
- **THEN** the backend SHALL unload the child `MonoDomain`, load the updated assembly from a shadow copy, and preserve host stability without requiring a process restart

#### Scenario: Native teardown releases managed handles before JIT cleanup

- **WHEN** the C# backend shuts down
- **THEN** all native-held `MonoGCHandle` instances SHALL be freed and the child domain unloaded before final runtime teardown
