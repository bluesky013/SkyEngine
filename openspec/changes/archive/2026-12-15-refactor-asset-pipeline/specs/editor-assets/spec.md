## MODIFIED Requirements

### Requirement: Cook and product state
`EditorAssetCatalog` SHALL map `AssetBuildRetCode::SKIPPED` to `Ready` product status, guard `trackedCooks` under `stateMutex`, use an atomic `graphBuilt` flag, and disconnect all tracked `BuildListener` subscriptions in `~EditorAssetCatalog()`.

#### Scenario: Skipped cook reports Ready and catalog teardown leaves no dangling listeners
- **WHEN** an incremental cook completes with `SKIPPED` or `EditorAssetCatalog` is destroyed while cooks are tracked
- **THEN** the catalog displays `Ready` for skipped targets and unsubscribes all listeners on destruction without dangling callbacks

### Requirement: Editor cook requests are deferred and deduplicated
`AssetCookService::RequestCook` SHALL offload source snapshot preparation and build submission onto `AssetExecutor::PushCookTask(...)` off the UI thread, support direct tracking of generated child assets, allow cooking scene sources (including `.usda`/`.usd`) whenever a registered `AssetBuilder` handles their extension, and serve `AssetMutationService::Import(..., cook=true)`.

#### Scenario: Import with cook=true routes through AssetCookService off the UI thread
- **WHEN** a user imports an asset with `cook=true` or requests a cook on a generated child or `.usda` scene
- **THEN** the request is deduplicated and prepared/executed on `cookPool` without blocking the UI thread

### Requirement: Cooking never blocks the UI thread
UI-thread cook triggers SHALL NOT perform synchronous source disk I/O, manifest locking, or `std::async`/`try-catch` blocking waits; project creation in `SandboxModule` SHALL run on an exception-free background `std::thread` with shared atomic/mutex state.

#### Scenario: Project creation and cook submission keep the UI responsive
- **WHEN** the editor creates a new project or submits a cook batch
- **THEN** neither operation executes blocking disk I/O or throws C++ exceptions on the UI thread
