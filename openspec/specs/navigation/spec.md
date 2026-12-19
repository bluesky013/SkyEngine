# navigation Specification

## Purpose

Define SkyEngine's render-agnostic navigation interface (`engine/navigation`: `Navigation`) and Recast/Detour plugin (`plugins/recast`: `RecastNavigation.Shared.Static`, `RecastNavigation.Runtime.Static`, `RecastNavigation.Static`, `RecastNavigation`, `NavigationBuilder.Static` / `SkyNavigation.Builder`, `RecastNavigation.Editor`, and optional `RecastNavigation.Render.Static`), covering geometry provider seams, tiled/full navmesh generation and LZ4-compressed persistence, synchronized async pathfinding, budgeted resident-manifest streaming, terrain LOD0 rebuilds, offline `.navmesh` cooking, and optional Aurora debug visualization, governed by `SKY_BUILD_RECAST`.

## Requirements

### Requirement: Render-Agnostic Navigation Interface, Recast Factory Lifecycle & Layer Isolation

`engine/navigation` (`Navigation`, STATIC, linking only `Framework`) SHALL expose `INavigationSystem`, `NaviMesh`, `NaviMeshGenerator`, `NaviPath`, `NaviQueryFilter`, `NaviDebugGeometry`, `INaviGeometryProvider`/`INaviGeometrySink`, `NaviMeshData`, and `Singleton<NaviMeshFactory>` with zero backend, terrain, physics, editor, or render types. `plugins/recast` (`SKY_BUILD_RECAST`) SHALL separate shared schema/config (`RecastNavigation.Shared.Static`), runtime subsystem (`RecastNavigation.Runtime.Static`), concrete Recast/Detour backend (`RecastNavigation.Static`, linking `Navigation`, `Physics`, `RecastNavigation.Shared.Static`, and `3rdParty::recast`), module entry (`RecastNavigation`), builder (`NavigationBuilder.Static` / `SkyNavigation.Builder`), editor (`RecastNavigation.Editor`), and optional render bridge (`RecastNavigation.Render.Static`). `RecastModule` SHALL register/unregister `NaviMeshFactory` symmetrically on `Start`/`Shutdown`, reject invalid/non-finite settings explicitly, tolerate null-backend operation without crashing, and isolate tile-cache allocators and mesh processors per `NaviMesh` instance across Worlds.

#### Scenario: Headless Recast backend registers symmetrically, rejects invalid settings, and isolates per-World meshes

- **WHEN** `RecastNavigation` loads without render or editor modules, creates meshes in two Worlds, rejects non-finite agent settings, and later unloads while retained meshes/tasks exist
- **THEN** both Worlds own isolated tile-cache/processor state, invalid settings fail explicitly without crashing, and shutdown clears factory creation while retaining live mesh/task ownership safely

### Requirement: Tiled & Full NavMesh Generation, Geometry Providers & Bounds-Validated Persistence

`RecastNaviMeshGenerator` and `RecastTileGenerator` SHALL rasterize both collision-component triangle meshes (exposing complete view ranges and derived AABBs) and all registered opaque `INaviGeometryProvider` world-space triangles using `bounds.min` as tile origin, deriving grid height from `rcCalcGridSize`'s `gh`, ensuring navmesh `maxTiles` covers tile-cache capacity, enforcing single ownership of `DT_COMPRESSEDTILE_FREE_DATA` buffers and null-safe `dtAllocNavMesh`/`dtAllocNavMeshQuery`/`dtFreeTileCache` lifetimes, and supporting incremental subset tile rebuilds and per-tile removal. Tile operations SHALL acquire LZ4 compression via `Framework`'s `CompressionManager` (failing explicitly when unavailable), and `NaviMeshData` persistence SHALL support both `Tiled` (`(tx, ty, layer)` blobs) and `Full` (versioned monolithic `dtNavMesh` blob) modes while validating mode/version, unique coordinate/layer keys, max 65,536 tile records, max 256 MiB aggregate payload, and remaining stream bytes before container allocation.

#### Scenario: Providers and collision meshes build tiled/full navmeshes and codec rejects forged allocation counts

- **WHEN** a build combines collision meshes and external `INaviGeometryProvider` triangles across non-square bounds, performs a single-tile subset rebuild, or decodes a tiny payload declaring `UINT32_MAX` tiles or duplicate layers
- **THEN** generated and incremental tiles match `bounds.min` coordinates without disturbing unaffected tiles, tiled and full exports round-trip cleanly via Framework LZ4, and invalid archives fail before allocating declared containers while clearing output

### Requirement: Synchronized Synchronous & Asynchronous Pathfinding

`NaviMesh` and `NavigationSystem` SHALL provide complete-path synchronous `FindPath` (projecting endpoints onto the navigable surface, rejecting disconnected corridors, null filters/queries, or exhausted searches, and clearing output on failure) plus off-tick `NaviPathQueryTask` submission with frozen submission-time `NaviQueryFilter` values, bounded active-query admission slots held until physical worker completion even when cancelled, atomic cancel-vs-terminal publication with immutable terminal results, and shared-read / exclusive-write synchronization where concurrent queries own independent Detour search contexts while mesh mutations exclude readers and cancel in-flight queries.

#### Scenario: Concurrent async path queries overlap under shared reads and cancel cleanly on mesh mutation

- **WHEN** multiple async path queries run concurrently while a caller mutates its local filter after submission, reaches the query admission budget, or triggers a navmesh tile change
- **THEN** concurrent queries overlap on independent Detour search contexts using frozen submission-time filter values, excess requests are refused until active tasks physically complete, and tile mutation cancels in-flight queries before modifying native topology

### Requirement: Budgeted Resident-Manifest Streaming & Terrain LOD0 Integration

`NavigationSystem` SHALL bind reflected cooked `NaviMesh` assets in eager or manifest-streamed mode, paging owned multi-layer coordinate manifests around a streaming focus with load/unload radius hysteresis on the world tick within a per-frame coordinate budget (without spawning async worker tasks solely to copy resident bytes), cancelling in-flight queries prior to tile mutation, prioritizing untried coordinates over bounded-backoff retries, tracking failed rollback/unload cleanup idempotently, and clearing loaded state on `OnNavMeshChanged`. Terrain integration (`NavigationTerrain`: `TerrainGeometryProvider` and `TerrainNavRebuildCoordinator`) SHALL emit upward-wound LOD0 quads clipped to requested bounds (never render clipmap LOD), report incomplete coverage so builds defer until terrain LOD0 is resident, and incrementally rebuild only nav tiles overlapping modified terrain tiles.

#### Scenario: Focus paging honors hysteresis and retry backoff while terrain LOD0 drives incremental rebuilds

- **WHEN** focus paging encounters a repeatedly failing nearest coordinate within a coordinate budget of one, or a terrain LOD0 tile changes beneath an existing navmesh
- **THEN** the failing coordinate backs off so healthy desired coordinates still install and rollback/cleanup remains idempotent, while terrain changes invalidate and rebuild only the overlapping nav tiles

### Requirement: Offline .navmesh Cooking, Deferred Editor Build & Aurora Debug Visualization

`SkyNavigation.Builder` / `NavigationBuilder.Static` (gated by `SKY_DEVELOP` or `SKY_BUILD_TEST`, linking only `Framework`, `Navigation`, and `RecastNavigation.Shared.Static` while backend owns `.navmesh` source metadata once) SHALL cook `.navmesh` scenes only after every attached component finishes explicit `Ready`/`Preparing`/`Failed` world preparation via bounded loader-pool polling without worker self-wait or guessed sleeps, reporting actor/component diagnostics on missing collision products or failed builds. `RecastNavigation.Editor` (`NavigationEditorService`) SHALL register Build Navigation and debug visibility actions via `EditorActionRegistry` and defer queued builds while components prepare without blocking UI, while optional `RecastNavigation.Render.Static` (`NavigationRenderBridge`) SHALL render plain `NaviDebugGeometry` triangles bound to canonical `gMaterial.tint` as depth-tested, depth-write-disabled translucent surfaces ordered after opaque scene geometry, retiring resources on disable, world switch, or shutdown.

#### Scenario: Offline cook waits for explicit collision preparation and editor debug overlay renders after opaque geometry

- **WHEN** `SkyNavigation.Builder` cooks a scene with asynchronously preparing collision products, or the editor triggers Build Navigation and enables debug visualization
- **THEN** cooking waits explicitly for `Ready` preparation (failing with actor/component diagnostics if binding fails) before emitting a navigable product, and the editor overlay renders translucent debug triangles over opaque ground without writing scene depth
