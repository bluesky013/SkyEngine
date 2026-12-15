## MODIFIED Requirements

### Requirement: Asset async uses the engine thread pool
`AssetExecutor` SHALL separate asset work across three pools: a bounded `ioPool` for parallel file/header/bulk reads, a `loaderPool` for dependency-driven deserialization, and a lazily-initialized `cookPool` for offline/editor cooking (zero cook threads spawned in shipped runtime). `~AssetExecutor()` SHALL drain all work and destroy `cookPool` before `ioPool`, `loaderPool`, and synchronization primitives.

#### Scenario: Runtime never starts cook worker threads when no cook is requested
- **WHEN** a shipped runtime loads cooked products through `AssetManager` without triggering cooks
- **THEN** `AssetExecutor` serves reads on `ioPool` and deserialization on `loaderPool` without spawning `cookPool` threads

### Requirement: Pending asset tasks can be drained
`AssetExecutor` SHALL track in-flight load tasks (`activeLoadTasks`) separately from cook tasks (`activeCookTasks`) so `WaitForLoads()` drains all multi-hop `ioPool`/`loaderPool` work safely even when invoked from a `cookPool` worker, and `WaitForAll()` drains all three pools and `inflightKeys` completely without an arbitrary pass cap.

#### Scenario: Cook worker drains multi-hop loads without deadlocking on itself
- **WHEN** a cook task running on `cookPool` calls `AssetExecutor::WaitForLoads()`
- **THEN** `WaitForLoads()` drains all queued `ioPool` and `loaderPool` tasks until `activeLoadTasks == 0` and returns without waiting on `cookPool`

### Requirement: Asset event callbacks are delivered on the main thread
`AssetManager` SHALL deliver asset load, reload, and cook completion notifications on the main thread through the framework event queue, without relying on any out-of-process worker monitor.

#### Scenario: Background load and cook completions fire on the main thread
- **WHEN** an async load or cook finishes on a worker pool
- **THEN** the completion event is marshaled to and delivered on the main thread
