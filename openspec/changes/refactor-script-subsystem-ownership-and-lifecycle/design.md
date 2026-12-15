## Context

SkyEngine treats cross-cutting engine subsystems (`Audio`, `Animation`, `Content`) with dedicated `*.Metadata` (unique reflection owner in `RegisterMeta()`) and `*.World` (unique `WorldSubSystemRegistry` owner) modules. Following the same pattern for `engine/script` prevents duplicate reflection across language plugins while keeping `Mcp` and language backends linked only to the lightweight `Script` core target.

## Decisions

### D1. Unique `Script.Metadata` and `Script.World` module owners
`ScriptComponent` and `ScriptWorldSubSystem` move into `Script.World.Static` (keeping existing `<script/...>` public header paths intact to avoid unnecessary churn). `Script.Metadata` reflects `ScriptPropertyOverride`, `ScriptComponentData`, and `ScriptComponent` once in `RegisterMeta()`; `Script.World` verifies `Script.Metadata` initialization and symmetrically registers/unregisters `ScriptWorldSubSystem`.

### D2. Weak handle validation instead of raw component pointer borrows
`ScriptWorldRegistry` (`Singleton<ScriptWorldRegistry>`) tracks active `World*` instances by runtime `Uuid`. `ScriptWorldOps` validates every `ScriptEntityHandle` / `ScriptComponentHandle` against the live `World` and `Actor` before touching properties, returning `ScriptErrorCode::STALE_HANDLE` after actor destruction or world teardown. `PythonScriptInstance` binds `self.transform` through a heap-typed `sky.component_handle` proxy rather than `ScriptObject::Borrow(*trans)`.

### D3. Isolated script modules, property overrides, and closed-loop reload
`ScriptComponentData::propertyOverrides` stores persistent JSON-encoded property overrides applied after `OnCreate` and before `OnStart`. `ScriptWorldSubSystem::Tick` uses `ComponentSlot` liveness flags ($O(N)$) and generation-cached backend pointers, invoking `runtime->ReloadModule(moduleKey)` before tearing down and re-instantiating reloaded components. `PythonEngine` executes file-based actor scripts into per-path isolated modules and implements `ReloadModule` for both file paths and `sys.modules` entries.

### D4. Process-unique Channel B C ABI (`SkyScriptHostApiV1`)
`ScriptHostHandleTable` (`Singleton`) owns both the `SkyScriptHostApiV1` dispatch table and per-thread last-error map so callers across module DLLs observe consistent error strings. Sequence and World/Actor/Component entry points are appended to `SkyScriptHostApiV1` with `structSize` versioning.
