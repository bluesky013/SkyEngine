## MODIFIED Requirements

### Requirement: Member access reflects C++ fields

The binding layer SHALL delegate reflected member access to `ScriptReflectionBridge`, exposing readable and writable Python attributes that update the underlying C++ field directly, including in-place mutations on nested registered structs via parent-anchored `ScriptObject` views.

#### Scenario: Read a member

- **WHEN** a script reads a member of an instance
- **THEN** it SHALL receive the current value of the underlying field

#### Scenario: Write a member

- **WHEN** a script assigns a writable member of an instance
- **THEN** the underlying field SHALL be updated

#### Scenario: Nested struct member writes in-place

- **WHEN** a script mutates a field on a nested reflected struct (`outer.inner.field = value`)
- **THEN** the mutation SHALL update `outer`'s underlying nested field directly without being lost on a temporary copy

#### Scenario: Const member is read-only

- **WHEN** a script assigns a member that is registered as const or accesses a non-const mutator on a const view
- **THEN** the assignment SHALL raise a Python `AttributeError` and SHALL NOT modify the underlying field

#### Scenario: Unknown member

- **WHEN** a script reads or writes an attribute that is not a reflected member
- **THEN** the access SHALL raise a Python `AttributeError`

### Requirement: Sequence containers are exposed and mutable

The binding layer SHALL expose reflected sequence members as Python sequence objects backed in-place by the underlying container when `addressFn` is available (falling back to setter writeback otherwise), supporting length, positive and negative indexed get/set/delete, iteration, `append`, `erase`, and `clear` without aliasing drift across multiple views.

#### Scenario: Length and indexing

- **WHEN** a script queries the length of a sequence member, indexes an element, or assigns `seq[i] = value`
- **THEN** it SHALL observe and update the underlying container's size and elements directly

#### Scenario: Multiple references stay synchronized

- **WHEN** a script holds two references to the same direct sequence member (`s1 = o.items; s2 = o.items`) and mutates through both
- **THEN** both references SHALL observe the same underlying container state without overwriting each other

#### Scenario: Append, erase, and clear

- **WHEN** a script appends to, erases from, or clears a sequence member
- **THEN** the underlying container SHALL reflect the change

### Requirement: Values convert between Python and C++

The binding layer SHALL convert values between Python and C++ through `ScriptReflectionBridge` for booleans, sign-extended signed and unsigned integers with range validation, floats, doubles, strings, signed and unsigned enums, reflected types, and reflected containers.

#### Scenario: Signed narrow integers round-trip accurately

- **WHEN** a script reads or writes negative `int8_t`, `int16_t`, or `int32_t` fields
- **THEN** the exact negative value SHALL round-trip without sign-extension corruption

#### Scenario: Out-of-range integer raises OverflowError

- **WHEN** a script assigns an integer outside the target C++ type's representable range (such as `500` to `int8_t` or `-1` to `uint8_t`)
- **THEN** the assignment SHALL raise a Python `OverflowError` and SHALL NOT truncate or modify the underlying field

#### Scenario: Nested reflected value

- **WHEN** a script reads a member whose type is itself registered
- **THEN** it SHALL receive a wrapped instance whose members are accessible and writable in-place when mutable

### Requirement: Interpreter lifecycle is guarded

The plugin SHALL initialize the interpreter once, SHALL record the initialized state, SHALL use heap-allocated Python helper types with proper heap-type reference counting in `tp_dealloc`, and SHALL execute two-phase teardown (releasing cached Python type references under the GIL before `Py_FinalizeEx()`, then freeing C++ backing buffers after finalization).

#### Scenario: Idempotent init

- **WHEN** initialization is requested more than once
- **THEN** the interpreter SHALL be initialized at most once and later calls SHALL succeed without re-initializing

#### Scenario: Safe two-phase shutdown

- **WHEN** shutdown runs after a successful initialization
- **THEN** the plugin SHALL restore the main thread state, release all cached Python type references before `Py_FinalizeEx()`, finalize the interpreter once, and release C++ backing buffers afterward

#### Scenario: Shutdown without init

- **WHEN** shutdown runs without a prior successful initialization
- **THEN** it SHALL be a no-op and SHALL NOT finalize an uninitialized interpreter

### Requirement: Scripts can be executed

The plugin SHALL implement `IScriptRuntime` execution methods (`EvalString`, `RunFile`, `LoadModule`, `InvokeGlobal`), SHALL read script files via UTF-8 paths (stripping optional UTF-8 BOM) instead of CRT `FILE*`, and SHALL populate `ScriptDiagnostic` with error category, source filename, line number, and formatted Python traceback on failure.

#### Scenario: Run a UTF-8 file

- **WHEN** a valid Python file is run via `RunFile` (including paths with non-ASCII characters or UTF-8 BOM)
- **THEN** the call SHALL succeed and the script's effects SHALL be observable

#### Scenario: Run a string and invoke global functions

- **WHEN** a Python source string defines a function and the host calls `InvokeGlobal`
- **THEN** the function SHALL execute with converted arguments and return its converted result

#### Scenario: Runtime and syntax errors report structured diagnostics

- **WHEN** a script fails to compile or raises an exception at runtime
- **THEN** `EvalString`/`RunFile` SHALL return `COMPILE_ERROR` or `RUNTIME_ERROR` populated with the filename, line number, and formatted traceback

## ADDED Requirements

### Requirement: Python backend registers with the unified script registry

`PythonModule` SHALL register a `PythonBackend` (`languageId = "python"`, `.py`) into `ScriptBackendRegistry` during `Init` and SHALL unregister it symmetrically during `Shutdown`, while preserving backward-compatible `PythonApi.h` functions.

#### Scenario: Module lifecycle registers and unregisters backend

- **WHEN** `PythonModule::Init` succeeds
- **THEN** `ScriptBackendRegistry::Get().Find("python")` and `FindByExtension(".py")` SHALL return the Python backend, and `PythonModule::Shutdown` SHALL remove that registration

### Requirement: Python plugin separates static implementation from module entry

`plugins/python` SHALL build its implementation into `PythonScript.Static`, compile only `PythonModule.cpp` into the `PythonModule` shared module target, and link `PythonRuntimeTest` against `PythonScript.Static` to preserve single-owner compilation.

#### Scenario: Single compilation owner verified

- **WHEN** CMake configures with `SKY_BUILD_PYTHON=ON` and `SKY_BUILD_TEST=ON`
- **THEN** every production `.cpp` in `plugins/python` SHALL have exactly one compilation owner and `PythonRuntimeTest` SHALL link `PythonScript.Static`

### Requirement: Composite reflection containers are exposed

The Python binding layer SHALL expose reflected `FixedArray` (`std::array`), `Optional` (`std::optional` mapped to `None` or unwrapped value), and `Associative` (`std::map`/`std::unordered_map` and `std::set`/`std::unordered_set`) members via `ScriptReflectionBridge`, supporting iteration, membership (`in`), `get`/`keys`/`values`/`items`/`update`/`add`/`discard`/`remove`/`clear`, readable `__repr__`, and atomic Python literal assignment (`list`/`dict`/`set`) that leaves existing containers unchanged on conversion failure.

#### Scenario: Optional, fixed array, map, and set round-trip in Python

- **WHEN** a script reads, iterates, mutates, or assigns Python literals to reflected `std::array`, `std::optional`, `std::map`, and `std::set` members
- **THEN** all valid changes SHALL persist in the underlying C++ object, `None` assignment SHALL reset `std::optional`, and invalid literal assignments SHALL fail atomically without corrupting existing contents

### Requirement: Worker threads can safely execute Python scripts

After `PythonEngine::Init` completes, the plugin SHALL release the main thread GIL via `PyEval_SaveThread()` so background/worker threads acquiring the GIL via `PyGILState_Ensure()` can execute scripts without deadlocking.

#### Scenario: Worker thread evaluates Python source

- **WHEN** a non-main thread invokes `PythonEngine::EvalString` after `Init` has completed on the main thread
- **THEN** the call SHALL acquire the GIL, execute cleanly, release the GIL, and complete without deadlocking

### Requirement: Host C++ objects and introspection utilities are exposed to Python

`PythonEngine` SHALL support injecting live borrowed `ScriptObject` instances via `SetGlobal` and reading Python globals back via `GetGlobal`; reflected Python objects SHALL provide value equality (`__eq__`/`__ne__`), readable `__repr__`, complete `__dir__` (including reflected member functions), type introspection (`sky.describe`), and engine logger hooks (`sky.log_info`/`log_warn`/`log_error`).

#### Scenario: Host injects live borrowed C++ object into Python

- **WHEN** C++ host code binds a mutable or const `ScriptObject::Borrow(...)` into `__main__` via `SetGlobal` and executes Python code
- **THEN** mutable mutations SHALL update the C++ object directly, const views SHALL reject mutations, and `GetGlobal` SHALL read Python values back into `Any`

#### Scenario: Introspection and value equality work on reflected objects

- **WHEN** Python inspects a reflected instance with `repr()`, `==`/`!=`, `dir()`, and `sky.describe()`
- **THEN** value equality SHALL reflect underlying C++ field values, `dir()` SHALL list reflected members and functions, and unbound subclasses skipping `super().__init__()` SHALL fail cleanly without crashing

### Requirement: Python script instances implement World component lifecycle

`PythonEngine::CreateInstance` SHALL instantiate Python classes (loaded via `scriptPath` and/or `moduleName`) as `IScriptInstance` handles, inject `actor_uuid`, `actor_name`, and a borrowed `TransformComponent` (`transform`) during `OnCreate`, dispatch optional `on_create`, `on_start`, `on_tick(dt)`, and `on_destroy` hooks, expose `SetProperty`/`GetProperty`, clear borrowed component references on teardown, and guard all `PyObject` operations against post-finalization interpreter teardown via a session generation counter.

#### Scenario: Actor script mutates TransformComponent and survives reload cleanly

- **WHEN** an `Actor` carries a `ScriptComponent` pointing to a `.py` file and class name and the `World` runs `StartSimulation`, `Tick`, `RequestReload`, and `StopSimulation`
- **THEN** `ScriptWorldSubSystem` SHALL route the `.py` extension to the Python backend, `on_tick` SHALL mutate the actor's `TransformComponent` in-place, `RequestReload` SHALL tear down the previous instance and instantiate a fresh one on the next `Tick`, and `on_destroy` SHALL run cleanly without dangling `TransformComponent` or stale `PyObject` references
