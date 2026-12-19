# script Specification

## Purpose

Define SkyEngine's unified backend-neutral scripting subsystem (`engine/script`: `Script`, `Script.World.Static`, `Script.Metadata`, `Script.World`) and shipped embedded Python backend (`plugins/python`: `PythonScript.Static`, `PythonModule`, gated by `SKY_BUILD_PYTHON`): cross-DLL multi-backend registry (`ScriptBackendRegistry`), structured non-throwing diagnostics, shared reflection bridge (`ScriptReflectionBridge`), flat C host ABI (`SkyScriptHostApiV1`), weak-handle World operations (`ScriptWorldOps`), backend-neutral `ScriptComponent`/`ScriptWorldSubSystem`, and statically linked CPython runtime bindings with per-path module isolation and hot reload; C# backend support remains deferred to active change `add-csharp-script-backend`.

## Requirements

### Requirement: Backend-Neutral Script Interface, Cross-DLL Registry & Non-Throwing Diagnostics

`engine/script` SHALL provide a `Script` static library (linking only `Framework`) with zero language-plugin dependencies, exposing `IScriptBackend`, `IScriptRuntime`, `IScriptInstance`, and cross-DLL `Singleton<ScriptBackendRegistry>` resolving coexisting backends by case-insensitive `languageId` or file extension (rejecting duplicate `languageId` registrations and supporting symmetric `Unregister`). Every `IScriptRuntime` operation SHALL report outcomes via `ScriptDiagnostic` (`ScriptErrorCode` with an exclusive `END` sentinel, message, source name, line number, and optional traceback) without throwing C++ exceptions, returning `ScriptErrorCode::UNSUPPORTED` for unimplemented optional capabilities.

#### Scenario: Multiple backends route by languageId/extension and report structured diagnostics

- **WHEN** multiple language backends register in `ScriptBackendRegistry` and a caller invokes an unsupported optional operation or executes a script with a syntax/runtime error
- **THEN** lookups by `languageId` and extension route independently (while duplicate `languageId` registration is rejected), unsupported capabilities return `ScriptErrorCode::UNSUPPORTED`, and errors populate `COMPILE_ERROR`/`RUNTIME_ERROR` with source location and traceback

### Requirement: Shared Reflection Bridge & Flat C Host ABI

`ScriptReflectionBridge` SHALL provide language-agnostic reflection operations over `SerializationContext`, supporting owned and parent-anchored in-place borrowed `ScriptObject` views, sign-extended range-checked integer and enum conversions (`ScriptErrorCode::OVERFLOW_RANGE`), `BORROWED_CONST` write and non-const-method rejection (`ScriptErrorCode::READ_ONLY`), and in-place `Sequence`, `FixedArray`, `Optional`, and `Associative` containers without aliasing drift. `GetScriptHostApiV1()` SHALL expose a process-unique cross-DLL `SkyScriptHostApiV1` table (with cross-DLL `GetLastError`, `FreeString`, reflected object/member/method/sequence operations, and handle-validated World/Actor/Component operations) serving managed JIT and native backends.

#### Scenario: In-place nested mutation, range/const enforcement, and C ABI object/World calls

- **WHEN** a caller mutates a nested composite member or sequence in-place through `ScriptReflectionBridge` or `SkyScriptHostApiV1`, reads negative narrow integers, attempts out-of-range or `BORROWED_CONST` writes, or mutates an actor's `TransformComponent` via `ComponentSetProperty`
- **THEN** nested and container writes update owners directly, negative narrow integers sign-extend accurately, out-of-range and const writes fail with `OVERFLOW_RANGE`/`READ_ONLY`, and `ComponentSetProperty` updates live actors while returning `STALE_HANDLE` after detach

### Requirement: World Script Ownership, Weak Handles & Deferred Hot Reload

`engine/script` SHALL separate World integration (`Script.World.Static`) from `Script`, designate `Script.Metadata` as sole process-wide reflection owner of `ScriptPropertyOverride`, `ScriptComponentData`, and `ScriptComponent`, and designate `Script.World` as sole owner of `ScriptWorldSubSystem`. `ScriptWorldOps` SHALL validate every `ScriptEntityHandle` and `ScriptComponentHandle` against `Singleton<ScriptWorldRegistry>` and live `World`/`Actor` ownership, returning `ScriptErrorCode::STALE_HANDLE` after actor destruction or world teardown. `ScriptWorldSubSystem` SHALL dispatch actors across multiple backends via generation-cached slots in `O(N)` per tick, apply persistent `propertyOverrides` between `OnCreate` and `OnStart`, and invoke `IScriptRuntime::ReloadModule` on deferred reload safe points before re-instantiating.

#### Scenario: Multi-backend World runs property overrides, deferred hot reload, and invalidates detached handles

- **WHEN** a World runs actors bound to different `languageId` values with `propertyOverrides`, triggers `RequestReload()` followed by `World::Tick()`, and later detaches an actor while a script retains its handles
- **THEN** startup applies configured overrides before `OnStart`, `Tick()` executes `ReloadModule` before recreating the instance, and detached handles report `IsValid() == false` and `ScriptErrorCode::STALE_HANDLE` without raw-pointer dereference

### Requirement: Embedded Static CPython Packaging, Lifecycle & Host Environment Contract

`plugins/python` (opt-in via `SKY_BUILD_PYTHON`, omitted from default runtime manifests, separating single-owner `PythonScript.Static` from `PythonModule` entry) SHALL provision CPython from source via bootstrap (`3RD_PATH/cpython`, failing CMake clearly when absent), link CPython core statically on all supported desktop platforms (`Py_NO_ENABLE_SHARED` on Windows, `libpython3.XX.a` on Unix, matching Debug/Release configuration) with Tier 1 extensions built in, optional Tier 2 modules, and bundled standard library resolved dynamically from install layout or environment override without hardcoded build paths. `PythonEngine` SHALL refuse initialization until the host environment is attached, register/unregister `PythonBackend` (`"python"`, `.py`) symmetrically while keeping `PythonApi.h` compatible, guard single initialization and two-phase teardown (releasing cached heap-allocated helper types under the GIL before `Py_FinalizeEx()`, then freeing C++ buffers, guarded by session generation), and release the main-thread GIL via `PyEval_SaveThread()` so worker threads acquire `PyGILState_Ensure()` without deadlocking.

#### Scenario: Static CPython resolves runtime stdlib, serves worker threads, and executes two-phase shutdown

- **WHEN** `PythonModule` initializes after host attachment with bundled stdlib (and no Python shared library), a worker thread calls `EvalString`, and `PythonModule` later shuts down
- **THEN** stdlib and Tier 1 built-in extensions import cleanly, worker execution completes without GIL deadlock, and two-phase teardown finalizes CPython exactly once while post-finalization calls are safely rejected

### Requirement: Python Reflection Bindings, Module Isolation & Component Lifecycle

`PythonEngine` SHALL lazily expose `SerializationContext` types to Python through `ScriptReflectionBridge` (constructors, in-place nested field/sequence/`FixedArray`/`Optional`/`Associative` mutation with atomic literal assignment, enums, methods, `__eq__`/`__ne__`, `__repr__`, `__dir__`, `sky.describe`, `sky.log_info`/`log_warn`/`log_error`, borrowed `SetGlobal`/`GetGlobal`, UTF-8/BOM-safe `RunFile`, `EvalString`, `LoadModule`, and `InvokeGlobal`). `PythonEngine::CreateInstance` SHALL load file-based actor scripts into per-path isolated modules rather than `__main__`, implement `ReloadModule` (`ScriptCapabilities::HOT_RELOAD`) and `DescribeProperties`, expose `self.transform` through a `ScriptWorldOps`-backed `sky.component_handle` proxy raising `ReferenceError` on stale handles, and dispatch `on_create`, `on_start`, `on_tick(dt)`, and `on_destroy`.

#### Scenario: Isolated Python actor script mutates transform via handle proxy and reloads cleanly

- **WHEN** an `Actor` carries a `.py` `ScriptComponent` that mutates `self.transform.translation`, triggers `RequestReload()`, and later detaches from the World
- **THEN** valid writes update `TransformComponent` in-place via `ScriptWorldOps`, reload re-executes the isolated module cleanly, and stale `sky.component_handle` accesses raise `ReferenceError` without use-after-free
