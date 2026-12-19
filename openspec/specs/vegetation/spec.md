# vegetation Specification

## Purpose

Define SkyEngine's render- and terrain-agnostic vegetation interface (`engine/vegetation`: `Vegetation`), plugin asset, deterministic placement, and cell-streaming implementation (`plugins/vegetation`: `Vegetation.Static`, `VegetationRender`), and optional terrain LOD0 surface bridge (`VegetationTerrain`: `TerrainSurfaceProvider`), governed by `SKY_BUILD_VEGETATION`.

## Requirements

### Requirement: Render- and Terrain-Agnostic Vegetation Interface & Surface Provider Seam

`engine/vegetation` (`Vegetation`, STATIC, linking only `Framework` with zero `render/`, `rhi/`, or `engine/terrain` dependencies) SHALL define `VegetationSpecies`, `VegetationBiome`, `VegetationPalette`, `VegetationPlacementConfig`, `VegetationInstance`, `IVegetationSystem`, plain-data render handoff (`VegetationRenderCell`, `IVegetationRenderAdaptor`, `Singleton<VegetationRenderFactory>`), and the abstract `IVegetationSurfaceProvider` / `IVegetationSurfaceListener` contract supplying world-space height, slope/normal, layer weights (`VegetationSurfaceSample`), streaming cell bounds/ranges, and region-change notifications. Vegetation placement and streaming SHALL consume surfaces exclusively through `IVegetationSurfaceProvider`, operating identically against synthetic or terrain providers and reporting surface unavailability rather than fabricating data when no provider is registered.

#### Scenario: Vegetation core builds without terrain or render headers and runs against a synthetic surface provider

- **WHEN** `Vegetation` compiles without Aurora or `engine/terrain` dependencies and runs with a synthetic `IVegetationSurfaceProvider` (or with no provider registered)
- **THEN** placement, streaming, and plain-data render handoff operate cleanly against the synthetic provider, and absent providers report unavailability without fabricating samples

### Requirement: Biomes, Palettes, Density Maps, Authored Instances & Deterministic Placement

`plugins/vegetation` (`Vegetation.Static` / `VegetationRender`) SHALL provide binary round-trippable `VegetationAsset` (addressable biomes, species palettes carrying mesh/billboard references, scale/rotation jitter, wind response, and density, world-space `VegetationDensityMap` payloads, and authored `VegetationInstance` overrides) and plain-data reflected `VegetationComponent` (`VegetationComponentData`). Procedural placement SHALL evaluate deterministically in world space from the surface provider's highest-detail height, slope, and layer weights combined with biome gating rules, density maps, distance density LOD bands, and seed (producing identical distributions regardless of evaluation order), substituting authored `VegetationInstance` lists in cells that contain them while keeping procedural placement elsewhere, and exposing render-free gameplay presence/density queries.

#### Scenario: Deterministic biome/slope/layer placement round-trips assets and honors authored instance overrides

- **WHEN** a `VegetationAsset` containing biome slope/layer rules, world-space density maps, and authored instances for selected cells is serialized, reloaded, and evaluated twice in different orders
- **THEN** serialization preserves all biomes, palettes, density payloads, and instances losslessly, procedural cells emit identical gated distributions, and cells with authored instances emit those overrides instead

### Requirement: Per-World Focus-Driven Cell Paging, Distance Density LOD & Async Prefetch

`VegetationSystem` (`IWorldSubSystem`, `IVegetationSurfaceListener`, `IVegetationSystem`) SHALL isolate biome configuration, cells, and placement state per World, paging provider-bounded cells around a settable focus position using load/unload radius hysteresis when surface data is resident, selecting per-cell distance density LOD bands with blended fades across band boundaries, preparing cell inputs asynchronously off-tick via `VegetationCellTask`, applying completed cells on the main thread within a configurable per-tick budget, and invalidating overlapping cells on `IVegetationSurfaceListener` notifications.

#### Scenario: Async cell paging applies within budget, blends density LOD bands, and isolates multiple Worlds

- **WHEN** focus moves across cells in two independent Worlds with more cells completing off-tick preparation than the per-tick budget allows
- **THEN** cells inside the hysteresis band stay resident without thrashing, distant bands reduce and blend density smoothly, at most the per-tick budget applies per frame, and cell state remains isolated per World

### Requirement: Optional Terrain LOD0 Surface Bridge

`VegetationTerrain` (`TerrainSurfaceProvider`, linking `Vegetation`, `Terrain`, and `Framework`) SHALL implement `IVegetationSurfaceProvider` from terrain LOD0 samples and tile addressing (aligning vegetation streaming cells to terrain tiles and never sampling render clipmap LODs) and forward `ITerrainChangeListener` terrain tile edits as `IVegetationSurfaceListener` notifications to invalidate affected vegetation cells, while remaining entirely optional to `Vegetation` and `Vegetation.Static`.

#### Scenario: Terrain LOD0 drives cell alignment and tile edits invalidate overlapping vegetation cells

- **WHEN** `TerrainSurfaceProvider` binds a World's terrain LOD0 field to `VegetationSystem` and a terrain tile is subsequently modified
- **THEN** vegetation samples terrain LOD0 height, slope, and splat weights aligned to terrain tiles, and the terrain tile edit invalidates and re-evaluates overlapping vegetation cells
