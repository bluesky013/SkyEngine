# navigation Delta Specification

## MODIFIED Requirements

### Requirement: Navigation codec validates allocation bounds

The navigation binary format SHALL validate mode (decoded as `uint32_t` and checked strictly `< NaviMeshExportMode::END`), version (supporting v1 legacy and v2 with `tileVoxels`, `maxTiles`, and off-mesh links), tile count, distinct coordinate/layer keys, declared payload sizes, and remaining encoded bytes before allocating containers. The codec SHALL support at most 65,536 tile records and 256 MiB aggregate payload. Invalid decode SHALL invalidate the archive and SHALL NOT overwrite the caller's existing valid output; invalid save SHALL fail explicitly rather than narrow oversized counts or payload sizes.

#### Scenario: Invalid decode preserves caller output

- **WHEN** `NaviMeshData::Load` encounters an out-of-range mode (`>= NaviMeshExportMode::END`), unsupported version, truncated buffer, or duplicate tile layer
- **THEN** the archive SHALL be invalidated and any pre-existing valid content in the target `NaviMeshData` SHALL remain unmodified

#### Scenario: Exact tile voxel width round-trips without float truncation

- **WHEN** a nav mesh is built with non-power-of-two `tileSize / cellSize` (such as `10.0 / 0.3`) and serialized in v2 format
- **THEN** `tileVoxels` and `maxTiles` SHALL round-trip intact and reload without tile-dimension mismatch

### Requirement: Collision geometry source preserved

The physics collision-mesh source SHALL gather static non-trigger collision bodies (`BodyKind::Static`) and SHALL exclude dynamic and kinematic bodies. Static primitive shapes (`Box`, `Sphere`, `Capsule`, `ConvexHull`, `HeightField`, and `Compound`) SHALL be triangulated alongside `TriangleMesh`, and negative-determinant world transforms SHALL flip triangle winding to preserve outward normals.

#### Scenario: Dynamic bodies excluded and static primitives baked

- **WHEN** a world contains a static Box floor, a static Sphere obstacle, and a dynamic Box body
- **THEN** the nav mesh build SHALL include the static floor and static sphere while excluding the dynamic body

### Requirement: Incremental rebuild

The generator SHALL support restricting a build to a subset of tiles, and `NaviMesh::ApplyBuild` SHALL apply incremental tile updates transactionally: if installing any rebuilt tile fails, previously present tiles for the affected coordinates SHALL be restored.

#### Scenario: Failed incremental install restores prior tiles

- **WHEN** `ApplyBuild` receives a corrupt tile payload for a coordinate that previously had valid tiles
- **THEN** `ApplyBuild` SHALL return false and the prior tiles SHALL remain queryable

## ADDED Requirements

### Requirement: Persistent world subsystem schema and asset root collection

`RecastModule::RegisterMeta` SHALL register the `"Navigation"` persistent schema with `WorldSubSystemRegistry::RegisterPersistentSchema`, providing `configType`, `makeDefaultConfig`, `validate`, and `collectAssetReferences`. When `NavigationSubSystemConfig::navMeshAsset` is non-empty, `collectAssetReferences` SHALL emit an `AssetProductReference` of type `"NaviMesh"` so Content and USD world cooking collect the cooked nav mesh product into world roots.

#### Scenario: Strict world validation and root collection

- **WHEN** a World asset or USD scene configures the `"Navigation"` subsystem with a `navMeshAsset` UUID
- **THEN** strict transient/world validation SHALL succeed and `WorldAssetData::roots` SHALL include the `navMeshAsset` UUID with type `"NaviMesh"`

### Requirement: Extended spatial navigation queries

`NaviMesh` and its Recast backend SHALL expose `FindNearestPoint`, `Raycast`, `FindRandomPoint`, and `FindRandomPointAroundCircle`, and `NaviPathQueryParam` SHALL allow configuring `searchExtents`, `allowPartialPath`, and `maxPoints`. Concurrent queries SHALL reuse pooled per-query `dtNavMeshQuery` contexts safely under shared mesh read locking.

#### Scenario: Spatial queries succeed on built nav mesh

- **WHEN** `FindNearestPoint`, `Raycast`, `FindRandomPoint`, and `FindRandomPointAroundCircle` are invoked on a built `RecastNaviMesh`
- **THEN** each SHALL return valid navigable positions or ray-hit coordinates respecting the supplied `NaviQueryFilter`

### Requirement: Dynamic obstacles via tile cache

`NaviMesh` and `INavigationSystem` SHALL expose runtime dynamic obstacle management (`AddCylinderObstacle`, `AddBoxObstacle`, `RemoveObstacle`, `UpdateObstacles`) backed by `dtTileCache`, ticked in `NavigationSystem::Tick`. A reflected `NavObstacleComponent` SHALL synchronize actor transforms to runtime obstacles.

#### Scenario: Dynamic obstacle blocks and restores paths

- **WHEN** a blocking cylinder or box obstacle is added across a narrow corridor and obstacles are updated
- **THEN** paths through the blocked corridor SHALL route around it or fail, and removing the obstacle SHALL restore the original direct path

### Requirement: Navigation areas, modifier volumes, and off-mesh links

Navigation SHALL define continuous `NaviAreaType` (with `END` sentinel) and `NaviPolyFlags`. `NavModifierVolumeComponent` SHALL mark overlapping voxels during tile generation (including carving `Blocked` holes and applying costed `Water`/`Road`/`Door`/`Grass` areas). `NavOffMeshLinkComponent` SHALL inject bidirectional or unidirectional off-mesh connections through `RecastTileCacheMeshProcessor` so paths traverse gaps or vertical drops.

#### Scenario: Off-mesh link bridges disconnected islands

- **WHEN** two disconnected walkable platforms are linked by a `NavOffMeshLinkComponent`
- **THEN** a path query from one platform to the other SHALL succeed via the link when the filter includes `NAVI_FLAG_JUMP` and SHALL fail when excluded

#### Scenario: Modifier volume changes path cost or blocks region

- **WHEN** a `NavModifierVolumeComponent` marks a region as `Blocked` or high-cost `Water`
- **THEN** paths SHALL avoid the marked region according to the query filter's area costs and flags

### Requirement: DetourCrowd multi-agent simulation

`engine/navigation` SHALL define `INavCrowd`, implemented by `RecastNavCrowd` (`dtCrowd`) in `plugins/recast`, exposed from `INavigationSystem::GetCrowd()`, and stepped in `NavigationSystem::Tick`. A reflected `NavAgentComponent` SHALL drive actor movement with local obstacle/agent avoidance.

#### Scenario: Crowd agents navigate to targets and avoid each other

- **WHEN** two `NavAgentComponent` actors are given crossing targets on a walkable nav mesh and the world ticks
- **THEN** both agents SHALL advance toward their targets while maintaining separation

### Requirement: Terrain-to-Recast runtime wiring and integration validation

`TerrainNavRebuildCoordinator` SHALL expand its LOD0 coverage probe by Recast's `borderSize * cellSize`, notify `INavigationSystem::OnNavMeshChanged()` after successful rebuild, wait only on its own generator task on shutdown, and back off repeated consecutive failures. `TerrainSystem` SHALL attach `TerrainNavigationBridge` automatically when a `"Navigation"` subsystem is present in the world. End-to-end tests SHALL verify flat terrain, steep-slope exclusion, and combined terrain + static physics collision builds through the real Recast backend.

#### Scenario: Flat/sloped terrain and combined collision build through Recast

- **WHEN** a world builds a nav mesh from terrain LOD0 (flat and sloped) and combined terrain + static physics collision
- **THEN** flat regions SHALL be walkable, regions steeper than `agentMaxSlope` SHALL be excluded, and combined collision geometry SHALL be respected in path queries

### Requirement: Editor bake-and-save, revision-cached debug overlays, and reflected tools panel

`NavigationEditorService` SHALL cache debug geometry by nav mesh revision/options, support categorized color-coded debug overlays (walkable mesh, obstacles, off-mesh links, crowd agents), expose a `Build & Save .navmesh` action, and provide a dockable reflected `Navigation Tools` panel via `EditorPanelProviderRegistry` + `ReflectedFormView` (with full `CommonPropertyKey` metadata on `NavigationSubSystemConfig`). `NaviMeshBuilder` SHALL validate workspace/path bounds, report `source.scene` via `CollectAdditionalInputFiles`, wait only on its generator task, and have unit test coverage (`NavigationBuilderTest`). USD builder/editor test suites SHALL include `SKY_USD_TEST_NAVIGATION` round-trip tests.

#### Scenario: Unchanged nav mesh skips debug geometry rebuild

- **WHEN** `NavigationEditorService::Append` runs across multiple frames without nav mesh revision or overlay option changes
- **THEN** `NaviMesh::BuildDebugGeometry` SHALL NOT be called repeatedly on unchanged frames
