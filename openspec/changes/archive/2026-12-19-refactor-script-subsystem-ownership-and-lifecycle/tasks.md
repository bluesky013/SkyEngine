## Tasks

- [x] Split `engine/script/CMakeLists.txt` into `Script`, `Script.World.Static`, `Script.Metadata`, and `Script.World`; add `ScriptMetadataModule.cpp` and `ScriptWorldModule.cpp` and wire into `configs/modules_{editor,game,asset_tool}.json`.
- [x] Add `ScriptErrorCode::STALE_HANDLE`, `ScriptWorldContext.h/.cpp` (`ScriptEntityHandle`, `ScriptComponentHandle`, `ScriptWorldRegistry`, `ScriptWorldOps`), and `ScriptBackendRegistry::GetGeneration()`.
- [x] Add `ScriptPropertyOverride` / `propertyOverrides` to `ScriptComponentData` and `DescribeProperties` to `IScriptInstance`.
- [x] Upgrade `ScriptWorldSubSystem` to register live worlds, apply property overrides, call `ReloadModule` before reload re-instantiation, cache backend/runtime pointers by registry generation, and eliminate $O(N^2)$ scans.
- [x] Upgrade `SkyScriptHostApiV1` with process-unique `Singleton` table/error storage, sequence container operations, and World/Actor/Component operations.
- [x] Upgrade `plugins/python` with handle-validated `sky.component_handle` proxy, isolated per-path script modules, `PythonEngine::ReloadModule`, and `DescribeProperties`.
- [x] Extend `ScriptBridgeTest` and verify `ScriptTest`, `Script.Metadata`, `Script.World`, `McpEditorTest`, and `CMakeSourceOwnership`.
