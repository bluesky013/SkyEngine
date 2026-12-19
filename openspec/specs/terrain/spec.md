# terrain Specification

## Purpose

Define SkyEngine's render-agnostic terrain interface (`engine/terrain`: `Terrain`), plugin asset, procedural generation, and LOD-aware streaming runtime (`plugins/terrain`: `Terrain.Static`, `TerrainRender`), offline builder (`TerrainBuilder.Static` / `SkyTerrain.Builder`), and cross-subsystem physics and navigation bridges (`TerrainPhysics`, `NavigationTerrain`), governed by `SKY_BUILD_TERRAIN`.

## Requirements

### Requirement: Render-Agnostic Terrain Interface, World Addressing & CPU Queries

`engine/terrain` (`Terrain`, STATIC, linking only `Framework` with zero Aurora or RHI dependencies) SHALL define `TerrainMeta` (tile vertex size, meters-per-vertex resolution, 16-bit unorm or 32-bit float height format, `heightScale`, `heightOffset`, tile counts, world origin, and per-tile LOD count), deterministic conversions between world positions, `TerrainTileCoord`, local texel offsets, and halved per-LOD resolutions, plus `ITerrainField`, `ITerrainSystem`, `ITerrainChangeListener`, and `TerrainRaycastHit`. `TerrainField` SHALL expose non-render CPU queries over loaded tiles for bilinearly interpolated world height (`sample * heightScale + heightOffset`), finite-difference unit normals, splatmap layer weights, and raycasts, explicitly reporting unavailable data for unloaded tiles or hole (`hasData = false`) entries rather than fabricating values.

#### Scenario: Core builds without rendering and CPU queries decode heights while reporting holes and unloaded tiles

- **WHEN** `Terrain` compiles without Aurora/RHI headers and CPU callers query heights, normals, splat weights, or ray intersections across loaded, unloaded, and hole tiles
- **THEN** loaded tiles return interpolated world heights (`sample * heightScale + heightOffset`), unit normals, and ray hits, while unloaded and hole tiles explicitly report no data available

### Requirement: Tiled Multi-LOD Terrain Assets, Logic-Only Components & Procedural Generation

`plugins/terrain` (`Terrain.Static` / `TerrainRender`) SHALL provide binary round-trippable `TerrainAsset` carrying `TerrainMeta`, an addressable tile manifest (coordinate, bounds, height range, available LODs, and `hasData` hole flag), per-tile multi-level halved LOD chains (`tileSize >> L`), and RGBA8 splatmap tiles (`ceil(layerCount / 4)` per terrain tile), alongside plain-data reflected `TerrainComponent` (`TerrainComponentData`) and render-free clipmap `TerrainLodDesc` data. `TerrainTileGenerateTask` and `TerrainBuilder.Static` / `SkyTerrain.Builder` SHALL share one render-free, off-thread, deterministic seeded world-space generator (layered noise with octaves, frequency, amplitude, lacunarity, gain, optional domain warp and ridged layers; normalized slope/height splatmap rules; and LOD0-downsampled coarse LODs) producing seamless, byte-identical tiles offline and on demand regardless of order or concurrency.

#### Scenario: Seeded generator produces seamless order-independent LOD chains identically offline and on demand

- **WHEN** adjacent tiles are generated offline via `SkyTerrain.Builder` and on demand during runtime streaming in different orders or concurrently with the same seed and `TerrainGenerateConfig`
- **THEN** shared tile borders match seamlessly, every tile's height, normalized RGBA8 splatmap, and halved LOD chain are byte-identical across offline and runtime modes, and `TerrainAsset` binary serialization round-trips without loss

### Requirement: Per-World LOD-Aware Proximity Paging & Asynchronous Prefetch

`TerrainSystem` (`IWorldSubSystem`, `ITerrainSystem`) SHALL isolate tile manifests, loaded `(coord, lod)` sets, and pending sets per World, paging each LOD level within growing per-LOD annuli using load/unload radius hysteresis around a settable focus position while never loading `hasData = false` hole tiles. `TerrainTileLoadTask` SHALL prepare or generate tile payloads asynchronously off-tick, apply completed payloads on the main thread within a configurable per-tick budget, cancel pending loads that drift beyond the unload radius before application, tolerate missing payloads without error, and invalidate loaded tiles whenever terrain data or manifests change.

#### Scenario: LOD-aware hysteresis paging enforces per-tick apply budgets, cancels drifted loads, and isolates Worlds

- **WHEN** streaming focus moves across LOD annuli in two independent Worlds with more tiles finishing prefetch than the per-tick budget and a pending tile drifting outside unload radius
- **THEN** near tiles load LOD0 while far annuli load coarser LODs, tiles within the hysteresis band remain stable, at most the per-tick budget applies per frame, drifted pending loads cancel cleanly, and paging in one World never alters the other

### Requirement: Cross-Subsystem Physics Collision & Navigation Geometry Bridges

`TerrainPhysics` (`TerrainCollisionLayer`, linking `Terrain.Static`, `Physics`, and `Framework`) SHALL create and destroy one static full-resolution LOD0 physics collider per loaded terrain tile in lockstep with tile load/unload, scoped per World without referencing render clipmap LODs and operable at game runtime. `NavigationTerrain` (`TerrainGeometryProvider`, `TerrainNavRebuildCoordinator`, `TerrainNavigationBridge`, linking `Navigation`, `Terrain`, and `Framework`) SHALL emit upward-wound world-space LOD0 triangles clipped at quad granularity to `INaviGeometrySink`, report incomplete coverage when overlapping LOD0 tiles are non-resident, and drive incremental navigation tile rebuilds via `ITerrainChangeListener`.

#### Scenario: Tile load/unload syncs full-resolution physics colliders and LOD0 navigation rebuilds per World

- **WHEN** terrain tiles load, change, or unload in a World hosting physics and navigation subsystems
- **THEN** `TerrainCollisionLayer` adds/removes matching full-resolution static colliders isolated to that World without render dependencies, and `TerrainGeometryProvider` emits clipped upward-wound LOD0 quads triggering incremental nav rebuilds on tile edits
