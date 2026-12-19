## 1. Phase 1 -- Unified `engine/script` abstraction (delivered)

- [x] 1.1 Create `engine/script` static library (`Script`) and test target (`ScriptTest`) in `engine/CMakeLists.txt` linking only `Framework`.
- [x] 1.2 Implement `ScriptStatus.h` (`ScriptErrorCode` with `END`, `ScriptExecutionModel`, `ScriptCapabilities`, `ScriptDiagnostic`, `ScriptBackendDesc`, `ScriptRuntimeConfig`) with zero C++ exceptions.
- [x] 1.3 Implement `ScriptValue.h` (`ScriptObject` with `OWNED_VALUE`, `BORROWED_MUTABLE`, `BORROWED_CONST` and parent `shared_ptr` lifetime anchor).
- [x] 1.4 Implement `ScriptReflectionBridge` covering type lookup, sign-extended/range-checked numeric and enum conversion, `addressFn` in-place nested struct/container access, `const` enforcement, and `Sequence`/`FixedArray`/`Optional`/`Associative` container operations.
- [x] 1.5 Implement `IScriptRuntime`, `IScriptBackend`, and cross-DLL `ScriptBackendRegistry : Singleton<ScriptBackendRegistry>`.
- [x] 1.6 Implement versioned flat C ABI `SkyScriptHostApiV1` and cross-DLL `ScriptHostHandleTable` for C# Mono / native / WASM backends.
- [x] 1.7 Add unit tests in `ScriptBridgeTest.cpp` and verify `ScriptTest` (`5/5` passed) and `CMakeSourceOwnership` (`26/26` passed).

## 2. Phase 1 -- `plugins/python` hardening and migration (delivered and live-verified on Win32)

- [x] 2.1 Split `plugins/python/CMakeLists.txt` into `PythonScript.Static`, `PythonModule`, and `PythonRuntimeTest` (single compile owner).
- [x] 2.2 Implement `IScriptRuntime` on `PythonEngine` and `PythonBackend : IScriptBackend`, registering/unregistering `"python"` symmetrically in `PythonModule`, and add `SetGlobal`/`GetGlobal` live borrowed object exchange.
- [x] 2.3 Fix GIL lifecycle (`PyEval_SaveThread` on init, `ScopedGil` per entry, `PyEval_RestoreThread` on shutdown) and two-phase teardown (`DetachReflectionBindings` before `Py_FinalizeEx`, storage cleanup after).
- [x] 2.4 Refactor `PythonBinding.cpp` onto `ScriptReflectionBridge`, switch helper types to `PyType_FromSpec` heap types with `Py_DECREF(type)` in `tp_dealloc`, fix signed integer/overflow/nested-struct/container-aliasing bugs, add `FixedArray`/`Optional`/`Associative(Map+Set)` with atomic literal assignment, and add `__repr__`/`__eq__`/`__dir__`/`sky.describe`/`sky.log_*`.
- [x] 2.5 Replace ANSI `fopen_s`/`PyRun_File` with UTF-8 BOM-safe loading + `Py_CompileStringExFlags`, eliminate MSVC `getenv` warnings, add full traceback/line diagnostics, and add `LoadModule`/`InvokeGlobal`/`CollectGarbage`.
- [x] 2.6 Fix `python/build_cpython.py` Windows build to pass `--no-tkinter --no-ctypes --no-ssl` to `PCbuild/build.bat` so excluded externals (notably `tcltk`) are skipped.
- [x] 2.7 Provision static `cpython` 3.13.9 in `3RD_PATH/cpython`, configure with `-DSKY_BUILD_PYTHON=ON`, build `PythonScript.Static` + `PythonModule` + `PythonRuntimeTest`, and pass live `PythonRuntimeTest` (`13/13`), `ScriptTest` (`5/5`), and `CMakeSourceOwnership` (`26/26`).

## 3. Phase 2 -- C# Mono backend (`plugins/script-csharp`, planned)

- [ ] 3.1 Finalize runtime selection decision (classic Mono `libmono-2.0` vs .NET CoreCLR `hostfxr`) and add opt-in third-party provisioning (`SKY_BUILD_CSHARP`, default OFF) in `cmake/thirdparty.json` + `Findmono.cmake`.
- [ ] 3.2 Create `plugins/script-csharp` (`CSharpScript.Static`, `CSharpScriptModule`, `CSharpRuntimeTest`) registering `"csharp"` (`.cs`/`.dll`) into `ScriptBackendRegistry`.
- [ ] 3.3 Implement root `MonoDomain` + shadow-copied reloadable child `MonoDomain`, `mono_thread_attach` guard, `MonoGCHandle` tracking, and deterministic teardown before `mono_jit_cleanup`.
- [ ] 3.4 Build managed bridge assembly `SkyEngine.Script.dll` binding `SkyScriptHostApiV1` (with `SafeHandle` wrapper for `SkyScriptObjectHandle`) plus metadata-driven C# binding generation for high-frequency engine types.
- [ ] 3.5 Verify `CSharpRuntimeTest` covering assembly loading, C ABI object/member/method round-trips, hot-reload cycle, and clean shutdown without handle leaks.

## 4. Phase 3 -- World/Component integration (delivered for backend-neutral core and Python; C# cross-language test deferred with Phase 2)

- [x] 4.1 Add backend-neutral `IScriptInstance`, `ScriptComponentData`, `ScriptComponent`, and `ScriptWorldSubSystem` in `engine/script` with reflection UI properties (`CATEGORY`/`LABEL`/`ORDER`) and `WorldSubSystemRegistry` registration.
- [x] 4.2 Wire main-thread safe-point script tick, simulation start/stop, `tickInEditor` handling, deferred reload draining, and `PythonScriptInstance` (`on_create`/`on_start`/`on_tick`/`on_destroy` + borrowed `TransformComponent` + property get/set + session-generation teardown safety).
- [x] 4.3 Add World/Actor integration tests in `ScriptTest` (`ScriptWorldTest.MultiBackendLifecycleReloadAndSimulationControl`, `ReentrantActorRemovalDuringTickIsSafe`, `7/7` passed) and `PythonRuntimeTest` (`WorldActorScriptComponentLifecycleAndTransformMutation`, `16/16` passed).
- [ ] 4.4 Add cross-language World integration test running Python and C# Mono scripts side-by-side once Phase 2 (`plugins/script-csharp`) is resumed.
