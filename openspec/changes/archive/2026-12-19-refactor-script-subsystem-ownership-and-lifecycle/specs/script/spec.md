## MODIFIED Requirements

### Requirement: World script components are backend-neutral

`engine/script` SHALL separate core contracts (`Script`) from World integration (`Script.World.Static`), SHALL expose `Script.Metadata` as the unique process-wide reflection owner of `ScriptPropertyOverride`, `ScriptComponentData`, and `ScriptComponent`, and SHALL expose `Script.World` as the unique owner of `ScriptWorldSubSystem`. `ScriptWorldSubSystem` SHALL apply persistent `propertyOverrides` between `OnCreate` and `OnStart`, SHALL invoke `IScriptRuntime::ReloadModule` on deferred reload safe points before re-instantiating, and SHALL resolve backends via generation-cached slots in $O(N)$ per tick.

#### Scenario: Reload invokes ReloadModule and applies property overrides

- **WHEN** a `ScriptComponent` with `propertyOverrides` runs `StartSimulation` and later triggers `RequestReload()` followed by `World::Tick`
- **THEN** `ScriptWorldSubSystem` SHALL apply configured property overrides on startup and SHALL call `ReloadModule` before recreating the instance on the next `Tick`

### Requirement: Flat C host ABI serves managed JIT and native script backends

`GetScriptHostApiV1()` SHALL return a process-unique `SkyScriptHostApiV1` table backed by a cross-DLL `Singleton` (including cross-DLL consistent `GetLastError`), supporting reflected object lifecycle, member access, method invocation, sequence container operations (`SequenceLength`/`Get`/`Set`/`Append`/`Clear`), and handle-validated World/Actor/Component operations (`WorldFindActorByName`/`ActorHasComponent`/`ComponentGetProperty`/`ComponentSetProperty`).

#### Scenario: C ABI mutates sequences and actor components without dangling pointers

- **WHEN** a C ABI consumer appends to a reflected sequence and mutates an actor's `TransformComponent` `translation.y` via `ComponentSetProperty`
- **THEN** the mutations SHALL take effect in-place and return `ScriptErrorCode::STALE_HANDLE` if the actor is later detached

## ADDED Requirements

### Requirement: Script World/Actor/Component access uses validated weak handles

`ScriptWorldOps` SHALL validate every `ScriptEntityHandle` and `ScriptComponentHandle` against `ScriptWorldRegistry` and live `World`/`Actor` ownership, returning `ScriptErrorCode::STALE_HANDLE` rather than dereferencing raw pointers after actor destruction or world teardown.

#### Scenario: Detached actor invalidates weak handles safely

- **WHEN** an `Actor` is detached from its `World` while a script retains its `ScriptEntityHandle` or `ScriptComponentHandle`
- **THEN** subsequent `ScriptWorldOps::IsValid` calls SHALL return `false` and property reads/writes SHALL return `ScriptErrorCode::STALE_HANDLE`
