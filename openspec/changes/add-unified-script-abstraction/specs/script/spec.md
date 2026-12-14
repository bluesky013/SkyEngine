## ADDED Requirements

### Requirement: Engine script interface is backend-neutral and cross-DLL discoverable

The engine SHALL provide a `Script` interface library under `engine/script` that depends only on `Framework` (and `Core`), SHALL NOT include or link any language plugin, and SHALL expose a process-wide `ScriptBackendRegistry` backed by `Singleton<ScriptBackendRegistry>` so multiple language backends can coexist and be resolved across DLL boundaries.

#### Scenario: Multiple backends register and route by language ID or extension

- **WHEN** a Python backend (`"python"`, `.py`) and a C# Mono backend (`"csharp"`, `.cs`/`.dll`) both register into `ScriptBackendRegistry`
- **THEN** lookups by `languageId` (case-insensitive) and by file extension SHALL resolve each backend independently, and duplicate registration of the same `languageId` SHALL be rejected

#### Scenario: Symmetric backend unregistration

- **WHEN** a language plugin shuts down and calls `Unregister`
- **THEN** the removed backend SHALL no longer be discoverable while other registered backends remain active

### Requirement: Script runtime operations report structured diagnostics without C++ exceptions

Every `IScriptRuntime` operation SHALL report outcomes through `ScriptDiagnostic` (`ScriptErrorCode` with an exclusive `END` sentinel, message, source name, line number, and optional traceback) and SHALL NOT throw C++ exceptions.

#### Scenario: Unsupported runtime capability fails explicitly

- **WHEN** a caller invokes an optional runtime operation (such as `ReloadModule` or `EvalString`) on a backend that does not support it
- **THEN** the runtime SHALL return `ScriptErrorCode::UNSUPPORTED` with a diagnostic message instead of crashing or throwing

#### Scenario: Syntax and runtime errors carry location diagnostics

- **WHEN** script compilation or execution fails
- **THEN** the returned `ScriptDiagnostic` SHALL distinguish `COMPILE_ERROR` from `RUNTIME_ERROR` and populate the source name, line number, and formatted stack trace when available from the runtime

### Requirement: Shared reflection bridge supports in-place borrowing and safe conversions

`ScriptReflectionBridge` SHALL provide language-agnostic reflection operations over `SerializationContext`, supporting owned values and parent-anchored in-place borrowed views (`ScriptObject`), sign-extended and range-checked scalar/enum conversions, `const` enforcement, and `Sequence`, `FixedArray`, `Optional`, and `Associative` containers.

#### Scenario: Nested composite field mutates owner in-place

- **WHEN** a caller retrieves a mutable direct composite member via `ScriptReflectionBridge::GetMember` and mutates a nested field via `SetMember`
- **THEN** the parent object's underlying field SHALL reflect the updated value directly without requiring a manual writeback

#### Scenario: Signed integers sign-extend and out-of-range writes fail

- **WHEN** a caller reads a negative narrow signed integer (`int8_t`, `int16_t`, `int32_t`) via `ReadInt64`
- **THEN** the exact negative value SHALL be returned, and attempting to construct a narrow integer or enum from an out-of-range value SHALL fail with `ScriptErrorCode::OVERFLOW_RANGE`

#### Scenario: Const object views block mutation and non-const methods

- **WHEN** a caller invokes `SetMember`, a container mutator, or a non-const member function on a `BORROWED_CONST` `ScriptObject`
- **THEN** the operation SHALL fail with `ScriptErrorCode::READ_ONLY` while `const` member functions continue to succeed

#### Scenario: Composite containers operate in-place

- **WHEN** a caller operates on a direct `Sequence`, `FixedArray`, `Optional`, or `Associative` member via `ScriptReflectionBridge`
- **THEN** reads, writes, appends, erases, clears, and optional resets SHALL update the underlying container in-place without aliasing drift across multiple views

### Requirement: Flat C host ABI serves managed JIT and native script backends

`engine/script` SHALL expose a versioned `extern "C"` dispatch table (`SkyScriptHostApiV1`) backed by a cross-DLL object handle table so managed runtimes (such as C# Mono / CoreCLR) and native/WASM runtimes (such as Rust) can inspect types, create/destroy object handles, access members (including in-place child handles), invoke reflected methods, and log without C++ ABI coupling.

#### Scenario: Managed or native consumer manipulates nested objects through C ABI

- **WHEN** a C ABI consumer creates an object handle via `CreateObject`, obtains a nested composite handle via `GetMember`, mutates a field via `SetMember`, invokes a method via `InvokeMethod`, and releases handles via `DestroyObject`
- **THEN** all operations SHALL succeed with `ScriptErrorCode::OK`, nested mutations SHALL be visible to the parent object, and returned UTF-8 strings SHALL be releasable via `FreeString`

### Requirement: Managed C# Mono backend supports isolated assembly domains and hot reload

When the optional `plugins/script-csharp` backend is enabled (`SKY_BUILD_CSHARP`), it SHALL register as `"csharp"` (`ScriptExecutionModel::JIT_MANAGED`) in `ScriptBackendRegistry`, bind `SkyScriptHostApiV1` into the managed bridge assembly, load user gameplay assemblies into a reloadable child `MonoDomain` from shadow-copied binaries, and release all `MonoGCHandle` references before domain unload or runtime shutdown.

#### Scenario: User assembly reloads without locking files on Windows

- **WHEN** a managed gameplay assembly is rebuilt and `ReloadModule` is invoked on the main thread safe point
- **THEN** the backend SHALL unload the child `MonoDomain`, load the updated assembly from a shadow copy, and preserve host stability without requiring a process restart

#### Scenario: Native teardown releases managed handles before JIT cleanup

- **WHEN** the C# backend shuts down
- **THEN** all native-held `MonoGCHandle` instances SHALL be freed and the child domain unloaded before final runtime teardown

### Requirement: World script components are backend-neutral

When World scripting integration is enabled, `ScriptComponent` and `ScriptWorldSubSystem` SHALL dispatch actor script lifecycle hooks (`OnCreate`, `OnStart`, `OnTick`, `OnDestroy`) through `engine/script` interfaces (`IScriptInstance` / `ScriptBackendRegistry`) without referencing any concrete script plugin, and SHALL drain hot-reload requests only on main-thread safe points.

#### Scenario: World runs scripts from multiple backends simultaneously

- **WHEN** a World contains actors bound to different registered `languageId` values (such as `"csharp"` and `"python"`)
- **THEN** `ScriptWorldSubSystem` SHALL resolve each actor's backend through `ScriptBackendRegistry` and drive its lifecycle independently
