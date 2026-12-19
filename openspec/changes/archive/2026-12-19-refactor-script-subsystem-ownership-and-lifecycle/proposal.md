> Status (2026-12-15): **implemented**; owner: `refactor-script-subsystem-ownership-and-lifecycle`.

## Why

The initial unified script layer (`add-unified-script-abstraction`) bundled core contracts, reflection bridge, C ABI, and World component/subsystem implementations into a single static `Script` library with no production module owner for `ScriptComponent::Reflect` or `ScriptWorldSubSystem`. In addition, Python script instances borrowed raw `TransformComponent*` pointers without lifetime anchors (risking UAF if retained or detached), `ScriptComponentData` lacked serialized property overrides, `ScriptWorldSubSystem` did not invoke `ReloadModule` on hot reload and ran $O(N^2)$ scans per tick, `PythonEngine::CreateInstance` executed script files into `__main__`, and `SkyScriptHostApiV1` used a per-DLL static `thread_local` error string while omitting sequence and World/Actor/Component operations.

## What Changes

- **Split `engine/script` targets and establish unique owners**:
  - `Script` (`STATIC`): core interfaces (`IScriptBackend`, `IScriptRuntime`, `IScriptInstance`), `ScriptBackendRegistry` (with generation tracking), `ScriptReflectionBridge`, `ScriptWorldContext` (`ScriptEntityHandle`, `ScriptComponentHandle`, `ScriptWorldRegistry`, `ScriptWorldOps`), and `SkyScriptHostApiV1`.
  - `Script.World.Static` (`STATIC`): `ScriptComponent`, `ScriptWorldSubSystem`.
  - `Script.Metadata` (module): process-unique `RegisterMeta()` owner for `ScriptComponentData`, `ScriptPropertyOverride`, and `ScriptComponent`.
  - `Script.World` (module): process-unique `WorldSubSystemRegistry` owner for `ScriptWorldSubSystem` (wired into `configs/modules_editor.json`, `configs/modules_game.json`, and `Script.Metadata` into `configs/modules_asset_tool.json`).
- **Safe weak handles & World/Actor context**: Add `ScriptErrorCode::STALE_HANDLE`, `ScriptEntityHandle`, `ScriptComponentHandle`, `ScriptWorldRegistry`, and `ScriptWorldOps`, and replace raw `TransformComponent*` borrows in `PythonScriptInstance` with handle-validated `sky.component_handle` proxies.
- **Persistent property overrides, introspection & closed-loop reload**: Add `ScriptPropertyOverride` / `propertyOverrides` on `ScriptComponentData`, `DescribeProperties` on `IScriptInstance`, generation-cached backend resolution and slot-based $O(N)$ `Tick()` in `ScriptWorldSubSystem`, `ReloadModule()` invocation before re-instantiation, and isolated per-file module execution + `PythonEngine::ReloadModule()` in `plugins/python`.
- **Harden Channel B (`SkyScriptHostApiV1`)**: Store the dispatch table and per-thread last-error map inside the process-unique `Singleton<ScriptHostHandleTable>` across DLLs, and append sequence (`SequenceLength`/`Get`/`Set`/`Append`/`Clear`) and World/Actor/Component (`WorldFindActorByName`/`ActorHasComponent`/`ComponentGetProperty`/`ComponentSetProperty`) operations.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `script`: Target split (`Script` vs `Script.World.Static` / `Script.Metadata` / `Script.World`), safe weak entity/component handles (`ScriptWorldOps`), persistent `propertyOverrides`, `IScriptInstance::DescribeProperties`, generation-cached $O(N)$ `ScriptWorldSubSystem` with closed-loop `ReloadModule`, and process-unique extended `SkyScriptHostApiV1`.
- `python`: Handle-validated `sky.component_handle` proxy replacing raw `TransformComponent` borrow, isolated per-file module execution (no `__main__` pollution), `PythonEngine::ReloadModule`, and `DescribeProperties`.

## Impact

- **Added**: `engine/script/include/script/ScriptWorldContext.h`, `engine/script/src/ScriptWorldContext.cpp`, `engine/script/module/ScriptMetadataModule.cpp`, `engine/script/module/ScriptWorldModule.cpp`.
- **Updated**: `engine/script/CMakeLists.txt`, `engine/script/{include,src,test}/*`, `plugins/python/{CMakeLists.txt,include,src,test}/*`, `plugins/mcp/editor/CMakeLists.txt`, `configs/modules_{editor,game,asset_tool}.json`.
