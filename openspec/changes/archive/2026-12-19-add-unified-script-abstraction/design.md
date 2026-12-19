## Context

SkyEngine follows a strict `engine/<feature>` interface versus `plugins/<backend>` implementation split (see `engine/physics` + `plugins/jolt`, `engine/network` + `plugins/network-enet`). All `*.Static` engine libraries are linked into each module DLL, so process-wide registries must inherit `sky::Singleton<T>` (stored in `Environment`). Error handling prohibits C++ exceptions (`throw` / `try` / `catch`) and RTTI `dynamic_cast`, and contiguous enums use an exclusive `END` sentinel.

Historically, `plugins/python` was implemented before a general script abstraction existed. As scripting requirements expand to cover both **tooling/automation** (CPython) and **high-throughput gameplay / hot-reload** (C# Mono, and optionally Lua/Luau or Rust/WASM), forcing all languages through a Python-shaped or boxing-only dynamic API would either degrade JIT/native throughput or duplicate binding logic across every backend.

## Goals / Non-Goals

**Goals**
- Provide a minimal, dependency-light `engine/script` interface library (linking only `Framework`) that hosts, editor tools, and World systems can consume without referencing any language plugin.
- Allow multiple script backends (e.g., `"python"` and `"csharp"`) to coexist in the same process and be discovered by `languageId` or file extension.
- Centralize language-agnostic reflection operations (`ScriptReflectionBridge`) with in-place field/container borrowing (`ScriptObject`), exact integer sign extension and overflow checks, `const` enforcement, and full support for `Sequence`, `FixedArray`, `Optional`, and `Associative` containers.
- Expose a stable, versioned flat C ABI (`SkyScriptHostApiV1`) so managed runtimes (C# Mono / CoreCLR) and native/WASM modules (Rust) integrate without C++ ABI coupling.
- Fix all correctness, lifecycle, GIL, encoding, diagnostics, and target-ownership issues in `plugins/python` while retaining backward compatibility with `PythonApi.h`.
- Establish a clear, implementable architecture for `plugins/script-csharp` (C# Mono) and World `ScriptComponent` / `ScriptWorldSubSystem` integration.

**Non-Goals**
- Abstracting VM internals (stack slots, GC object headers, bytecode formats, or debugger wire protocols) inside `engine/script`.
- Building or shipping CPython/Mono binaries by default in non-script builds (all language plugins remain opt-in).
- Replacing `add-android-python-runtime` or `add-python-ssl` ownership of Android CPython packaging and static OpenSSL TLS support.
- Adding Lua or Rust/WASM plugins in this change (their compatibility is preserved by the contract, not implemented here).

## Decisions

### D1. Three-layer host-boundary architecture (unify contracts, not VM internals)

Different scripting families have fundamentally different execution and memory models:

| Class | Examples | Strength | Preferred Binding Path |
|---|---|---|---|
| Lightweight embedded VM | Lua / Luau / QuickJS | Multi-VM isolation, tiny footprint, fast reload | Channel A (`ScriptReflectionBridge`) + selective fast bindings |
| Ecosystem interpreter | CPython (`plugins/python`) | Editor automation, tooling, pipelines, AI/ML | Channel A (`ScriptReflectionBridge`) + `.pyi` stub generation |
| Managed JIT / AOT / Native | C# Mono (`plugins/script-csharp`), CoreCLR, Rust/WASM | Strong typing, JIT/AOT speed, zero-boxing hot paths | Channel B (`SkyScriptHostApiV1` + codegen / internal calls) |

`engine/script` therefore standardizes only the **host-script boundary**:
1. **Backend registry & runtime lifecycle** (`ScriptBackendRegistry`, `IScriptBackend`, `IScriptRuntime`, `ScriptDiagnostic`).
2. **Channel A -- Dynamic reflection bridge** (`ScriptObject` + `ScriptReflectionBridge`) for interpreted backends and dynamic fallback.
3. **Channel B -- Flat C host ABI** (`SkyScriptHostApiV1` + cross-DLL `ScriptHostHandleTable`) for managed JIT and native/WASM backends.

### D2. In-place borrowing with parent lifetime anchoring (`ScriptObject`)

Previously, `PythonBinding` wrapped every reflected object in an owned `Any` copy returned by `getterConstFn`. That caused silent data loss on `outer.inner.x = 1` and $O(N)$ deep-copy writebacks plus aliasing bugs on sequences (`s1 = o.items; s2 = o.items`).

`ScriptObject` represents three storage modes (`OWNED_VALUE`, `BORROWED_MUTABLE`, `BORROWED_CONST`):
- When `ScriptReflectionBridge::GetMember` accesses a registered composite or container member that exposes `TypeMemberNode::addressFn`, it borrows the subobject's storage directly in-place and retains the parent's `std::shared_ptr<void>` anchor.
- If the script drops the parent reference while retaining the child view (`ref = o.inner; del o`), the anchor keeps the parent `Any` storage alive -- preventing use-after-free while preserving direct mutation of fixed-offset subobjects and container headers.
- Container element reads (`SequenceGet`, `AssociativeGet`) return value copies while element writes (`SequenceSet`, `AssociativeSet`) mutate in-place, preventing dangling pointers if a container reallocates.
- Members without `addressFn` (custom getter/setter pairs) cleanly fall back to owned copies plus setter writeback.

### D3. Exact numeric conversions, `const` enforcement, and safe type lookup

- `ScriptReflectionBridge` dispatches numeric reads/writes via `StaticTypeInfo::primitiveKind` and `readEnum`/`Any::CreateEnum`, eliminating unextended `memcpy` reads of signed narrow integers (`int8_t`/`int16_t`/`int32_t`) and rejecting out-of-range values with `ScriptErrorCode::OVERFLOW_RANGE`.
- `SetMember` and container mutators reject `BORROWED_CONST` views and read-only members with `ScriptErrorCode::READ_ONLY`; `InvokeFunction` rejects non-const member functions on const views.
- Dynamic backends cache bindings by `Uuid` and member name rather than raw `TypeNode*` / `TypeMemberNode*` pointers, re-resolving through `SerializationContext` so `Unregister()` never leaves dangling pointers.

### D4. Hardened CPython plugin lifecycle (`plugins/python`)

- **Target split**: `PythonScript.Static` (`STATIC`, `PIC ON`, links `Script`, `Framework`, `3rdParty::cpython`) owns all production sources; `PythonModule` compiles only `PythonModule.cpp`; `PythonRuntimeTest` links `PythonScript.Static`.
- **GIL discipline**: `PythonEngine::Init` releases the main thread GIL via `PyEval_SaveThread()` after initialization completes. Every entry point (`EvalString`, `RunFile`, `LoadModule`, `InvokeGlobal`, `CollectGarbage`) acquires the GIL via RAII `ScopedGil` (`PyGILState_Ensure`/`Release`), preventing deadlocks when called from worker threads.
- **Two-phase teardown & heap types**: Helper types (`sky.function`, `sky.sequence`, `sky.fixed_array`, `sky.map`) and reflected types are created as heap types via `PyType_FromSpec`. All `tp_dealloc` implementations release the heap type reference (`Py_DECREF(type)` after `type->tp_free(self)`). `Shutdown()` restores the saved main thread state, invokes `DetachReflectionBindings()` while the interpreter is alive to `Py_DECREF` all cached `PyTypeObject*`, calls `Py_FinalizeEx()`, and only afterward frees C++ backing buffers (`ReleaseReflectionBindingStorage()`).
- **Unicode paths & rich diagnostics**: `RunFile` reads UTF-8 source via `std::filesystem::path(std::u8string)` (stripping optional UTF-8 BOM) and compiles via `Py_CompileStringExFlags` + `PyEval_EvalCode`. Errors populate `ScriptDiagnostic` with `COMPILE_ERROR` vs `RUNTIME_ERROR`, filename, deepest traceback line number, and formatted `traceback.format_exception` text.

### D5. C# Mono backend architecture (`plugins/script-csharp`, Phase 2)

To prioritize C# Mono without distorting `engine/script`, `plugins/script-csharp` will plug into the exact same contracts:

```text
+-------------------------------------------------------------------+
| Host / World / Editor  (consumes only engine/script interfaces)   |
+---------------------------------+---------------------------------+
                                  | ScriptBackendRegistry ("csharp")
                                  v
+-------------------------------------------------------------------+
| plugins/script-csharp  (CSharpScript.Static + CSharpScriptModule) |
|  - MonoRuntime : IScriptRuntime (JIT_MANAGED | LOAD_MODULE |      |
|                  HOT_RELOAD | STATIC_C_ABI)                       |
|  - Root MonoDomain (process-lived) + Child AppDomain (reloadable) |
|  - Registers SkyScriptHostApiV1 via mono_add_internal_call / ptr  |
+---------------------------------+---------------------------------+
                                  | Managed <-> Native C ABI
                                  v
+-------------------------------------------------------------------+
| Managed Assemblies                                                |
|  - SkyEngine.Script.dll (P/Invoke / InternalCall wrappers,        |
|    SafeHandle for SkyScriptObjectHandle, generated typed structs) |
|  - GameScripts.dll (loaded from shadow copy for Windows reload)   |
+-------------------------------------------------------------------+
```

Key Mono design rules:
1. **Two-domain isolation for hot reload**: Keep the root `MonoDomain` alive for the module session and load user assemblies into a dedicated child `MonoDomain` (`mono_domain_create_appdomain`) from shadow-copied `.dll`/`.pdb` files so rebuilding C# projects on Windows never collides with locked DLLs. `ReloadModule` snapshots reflected script fields, unloads the child domain (`mono_domain_unload`), recreates it, reloads the new assembly, and restores state on the main thread safe point.
2. **Flat C ABI + generated fast-path bindings**: Bind `SkyScriptHostApiV1` via `mono_add_internal_call` (or pass the `SkyScriptHostApiV1*` table into `SkyEngine.Script.HostBridge.Initialize(IntPtr api)`). Keep high-frequency math/transform/World APIs as direct blittable `extern "C"` calls rather than boxing through `Any`.
3. **Thread attachment & GC handle discipline**: Any native thread invoking Mono attaches via a scoped `mono_thread_attach` guard; native references to managed script instances hold `MonoGCHandle` (`mono_gchandle_new` / `mono_gchandle_free`) and release all handles before `mono_domain_unload` and `mono_jit_cleanup`.
4. **Opt-in build & packaging**: Gate with `SKY_BUILD_CSHARP` (default OFF) and provision Mono libraries + BCL (`mscorlib.dll` / `System.*.dll`) under `3RD_PATH/<platform>/mono` via `cmake/thirdparty.json`.

### D6. World / Component and Editor integration path (Phase 3)

Once at least Python and C# Mono runtimes are verified:
- Add backend-neutral `IScriptInstance` (lifecycle hooks: `OnCreate`, `OnStart`, `OnTick`, `OnDestroy`, plus reflected property snapshot/apply) in `engine/script`.
- Add `ScriptComponentData` (persistent reflected fields: `languageId`, `scriptPath`/`assemblyName`, `className`, `enabled`, serialized property overrides) and `ScriptWorldSubSystem` registered in `WorldSubSystemRegistry`.
- Editor Inspector edits `ScriptComponentData` and exposed script fields through `ReflectedFormView`; reload requests enqueue and drain on the main-thread editor tick (never synchronously inside UI input events).

## Risks / Trade-offs

- **[CPython repeated finalize limitations]** -> Even with proper two-phase teardown and heap types, CPython C extensions (notably `_ssl`/`_decimal`) carry upstream limitations across repeated `Py_Initialize`/`Py_FinalizeEx` cycles in one process. Production hosts should initialize CPython once per process session; tests that cycle `Init`/`Shutdown` remain guarded and clean for core + reflection paths.
- **[`cpython` absent in default Win32 `3RD_PATH`]** -> `SKY_BUILD_PYTHON` defaults to OFF and `D:/Code/Engine/sky_3rd/Win32` currently omits `cpython`. Phase 1 verified `PythonScript` via standalone MSVC compilation against Python 3.13 headers; full `PythonRuntimeTest` execution remains an explicit pending validation task once `cpython` is built.
- **[Mono runtime maintenance & AOT platforms]** -> Classic Mono JIT works well on desktop (Windows/macOS/Linux) and Android, while iOS requires AOT or CoreCLR/NativeAOT. Keeping `SkyScriptHostApiV1` pure C ABI allows swapping or adding a CoreCLR/NativeAOT backend later without changing `engine/script` or user-facing contracts.
- **[Handle lifetime in `SkyScriptHostApiV1`]** -> C ABI handles are explicit (`CreateObject` / `DestroyObject`); managed wrappers (`SafeHandle` / `IDisposable` in C#) must pair creation with deterministic disposal/finalization to prevent handle leaks.

## Open Questions

- Whether C# scripting should target **classic Mono** (`libmono-2.0` + `MonoDomain` unload) or **.NET 8+ CoreCLR (`hostfxr` + `AssemblyLoadContext(isCollectible: true)`)** for desktop-first development (the `engine/script` ABI and `IScriptBackend` contract support both without modification).
- Whether `ScriptComponent` metadata belongs in `engine/script` (static lib) or a dedicated `Script.World` / `Script.Metadata` target pair matching the Audio/Content pattern.
