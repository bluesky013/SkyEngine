## MODIFIED Requirements

### Requirement: Python script instances implement World component lifecycle

`PythonEngine::CreateInstance` SHALL load file-based actor scripts into per-path isolated Python modules rather than polluting `__main__`, SHALL implement `PythonEngine::ReloadModule` (`ScriptCapabilities::HOT_RELOAD`) for both file paths and named `sys.modules` modules, SHALL expose `self.transform` through a handle-validated `sky.component_handle` proxy backed by `ScriptWorldOps` (raising `ReferenceError` on stale handles instead of dereferencing raw pointers), and SHALL implement `DescribeProperties`.

#### Scenario: Python actor script uses isolated module and safe handle proxy

- **WHEN** a Python `ScriptComponent` mutates `self.transform.translation` and later undergoes `RequestReload` or actor detachment
- **THEN** valid accesses SHALL update `TransformComponent` via `ScriptWorldOps`, reload SHALL re-execute the isolated script module, and stale proxy accesses SHALL raise `ReferenceError` without UAF
