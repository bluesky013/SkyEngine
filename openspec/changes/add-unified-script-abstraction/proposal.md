> Status (2026-12-15): **active**; owner: `add-unified-script-abstraction`. Phase 1 (`engine/script` core abstraction, reflection bridge, flat C ABI, `plugins/python` hardening/ergonomics, Win32 static CPython 3.13.9 provisioning) and Phase 3 (`IScriptInstance`, `ScriptComponent`, `ScriptWorldSubSystem`, `PythonScriptInstance`, and World/Actor integration tests) are implemented and live-verified; Phase 2 (`plugins/script-csharp`) remains explicitly deferred until requested.

## Why

Scripting in SkyEngine currently exists only as a standalone `plugins/python` module with no engine-side interface layer. That coupling creates four problems:

1. **No backend-neutral contract**: hosts, tools, and future World/Editor features cannot invoke or discover script runtimes without depending directly on `plugins/python` headers or CLI flags.
2. **Duplicated, error-prone reflection binding logic**: `plugins/python` hand-rolled numeric reads/writes, container wrappers, and type caching, introducing signed-integer sign-extension bugs, silent overflow truncation, broken nested-struct/container writebacks, heap-type refcount leaks, GIL deadlock on worker threads, ANSI file-path failures, and missing tracebacks.
3. **High maintenance cost for a single runtime model**: CPython is well-suited for editor automation, tooling, and pipeline scripts, while managed/JIT runtimes (such as C# Mono) and lightweight embedded runtimes (such as Lua/Luau or WASM/Rust) require a flat C ABI and distinct domain/hot-reload lifecycles rather than per-call `Any` reflection boxing.
4. **Target ownership gap**: `plugins/python` previously compiled its implementation directly into `PythonModule` and linked `PythonRuntimeTest` against the module target rather than a dedicated static implementation target.

Introducing a genuinely new cross-language `script` domain separates backend-neutral host contracts (`engine/script`) from concrete language plugins (`plugins/python`, future `plugins/script-csharp`, `plugins/script-lua`, `plugins/script-wasm`) while keeping `python` as the domain governing CPython embedding and packaging specifics.

## What Changes

- **Add `engine/script` (`Script` static library + `ScriptTest`)**:
  - Define `ScriptStatus.h` (`ScriptErrorCode`, `ScriptExecutionModel`, `ScriptCapabilities`, `ScriptDiagnostic`, `ScriptBackendDesc`, `ScriptRuntimeConfig`) using explicit status returns without exceptions.
  - Define `ScriptValue.h` (`ScriptObject`) supporting both owned `Any` values and parent-anchored in-place borrowed views (`BORROWED_MUTABLE` / `BORROWED_CONST`).
  - Define `ScriptReflectionBridge` sharing type lookup, sign-extended and range-checked numeric/enum conversion, `addressFn`-based in-place member/container access, `const` enforcement, and `Sequence`/`FixedArray`/`Optional`/`Associative` container operations across dynamic backends.
  - Define `IScriptRuntime`, `IScriptBackend`, and cross-DLL `ScriptBackendRegistry : Singleton<ScriptBackendRegistry>` supporting multiple concurrent language backends routed by `languageId` or file extension.
  - Define versioned flat C ABI `SkyScriptHostApiV1` (`ScriptHostApi.h`) backed by a cross-DLL handle table so managed JIT (C# Mono / CoreCLR) and native/WASM (Rust) runtimes can call engine reflection and logging without C++ ABI coupling.
- **Refactor and harden `plugins/python`**:
  - Split `plugins/python` into `PythonScript.Static`, `PythonModule`, and `PythonRuntimeTest` (linking `PythonScript.Static`).
  - Implement `IScriptRuntime` on `PythonEngine` and `IScriptBackend` on `PythonBackend`, registering/unregistering `"python"` symmetrically in `PythonModule::Init`/`Shutdown`.
  - Fix GIL lifecycle (`PyEval_SaveThread` after init, `ScopedGil` per call, `PyEval_RestoreThread` before teardown), two-phase finalization (`DetachReflectionBindings` before `Py_FinalizeEx`, storage release after), heap-type `Py_DECREF(type)` hygiene, thread-safe non-dangling type lookup, UTF-8 file loading with BOM stripping, structured traceback diagnostics, and in-place nested struct/container bindings.
- **Specify C# Mono backend (`plugins/script-csharp`) and World/Component script integration**:
  - Define the architecture, AppDomain hot-reload contract, internal-call / `SkyScriptHostApiV1` binding path, and `ScriptComponent` / `ScriptWorldSubSystem` lifecycle contracts for subsequent implementation phases.

## Capabilities

### New Capabilities

- `script`: Backend-neutral scripting engine interface, multi-backend registry, shared reflection bridge with in-place borrowing, flat C host ABI (`SkyScriptHostApiV1`), managed JIT/Mono domain contract, and World/Component script lifecycle contract.

### Modified Capabilities

- `python`: Align `plugins/python` with `engine/script` (`IScriptBackend`/`IScriptRuntime`), split static implementation and module targets, enforce GIL/finalization/heap-type safety, add UTF-8 execution and traceback diagnostics, and delegate reflection bindings to `ScriptReflectionBridge` with in-place nested struct and composite container support.

## Impact

- **New module**: `engine/script` (`Script`, `ScriptTest`), added to `engine/CMakeLists.txt`; links only `Framework` (and `Core` transitively), zero plugin or third-party runtime dependencies.
- **Modified plugin**: `plugins/python` (`PythonScript.Static`, `PythonModule`, `PythonRuntimeTest`); preserves `PythonApi.h` C exports and opt-in `SKY_BUILD_PYTHON` default-OFF gating.
- **Future plugins (Phase 2/3)**: `plugins/script-csharp` (Mono, gated by `SKY_BUILD_CSHARP`, default OFF) and optional `ScriptComponent` / `ScriptWorldSubSystem` integration.
- **Unchanged boundaries**: `add-android-python-runtime` and `add-python-ssl` remain separate owners for Android CPython cross-build/APK packaging and static OpenSSL TLS integration. No commit or archive action is performed automatically.
