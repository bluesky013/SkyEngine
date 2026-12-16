# Upgrade Navigation System (Phases A, B, and C)

## Why

A full code audit of SkyEngine's navigation stack (`engine/navigation`, `plugins/recast`, `plugins/jolt`, `plugins/terrain/navigation`, `engine/core` OctTree) uncovered three groups of gaps preventing production gameplay and authoring use:

1. **Critical correctness, persistence, and wiring defects (Phase A)**:
   - Float32 truncation in `RecastNaviMesh::InitTileCache` (`static_cast<int>(tileSize / cellSize)`) mismatches `RecastNaviMeshGenerator` (`FloorTo<int>`), causing tile loads to fail on default parameters (e.g. `10.0 / 0.3`).
   - `RecastModule` does not call `WorldSubSystemRegistry::RegisterPersistentSchema("Navigation", ...)` or provide `collectAssetReferences`, breaking strict world persistence validation and cooked `navMeshAsset` dependency collection (Content and USD).
   - `PhysicsSystem::GatherCollisionMeshes` ignores `BodyKind` (baking dynamic bodies into static navmeshes) and skips static primitive shapes (`Box`, `Sphere`, `Capsule`, `ConvexHull`, `HeightField`, `Compound`). Negative-scale transforms invert triangle winding.
   - `RecastNaviMesh::ApplyBuild` deletes old tiles before checking new tile installation (non-transactional), `RecastNaviMeshGenerator` leaks raw `TriangleMesh` when `views` is empty, `RecastNaviMesh::QueryPath` heap-allocates/frees `dtNavMeshQuery` per query, `NaviMeshData::Load` clears valid output on error and lacks `END` enum sentinels, `Octree::ForeachWithBoundTestWith` omits child AABB culling, `NaviMeshBuilder` lacks tests, path-traversal checks, and scene input fingerprinting, and `TerrainNavigationBridge` is unwired in runtime and omits Recast's border margin during LOD0 checks.
   - Layering / dead-code issues: `friend class NavigationSystem` in `engine/navigation/include/navigation/NaviMesh.h`, `RecastNavigation.Shared.Static` leaking `plugins/recast/include`, divergent default agent/voxel configs, unused `PrepareForBuild` / `NaviLocation` / `RecastTileCacheContext` / empty `.cpp` files, and global `TaskExecutor::Get()->WaitForAll()` in builder/terrain rebuild.
2. **Missing runtime gameplay pathfinding capabilities (Phase B)**:
   - Only `QueryPath` exists (missing `FindNearestPoint`, `Raycast`, `FindRandomPoint`, `FindRandomPointAroundCircle`, configurable extents / partial-path / max-points options).
   - `dtTileCache` is already initialized with 128 obstacle slots but never exposed or ticked (`AddCylinderObstacle`, `AddBoxObstacle`, `RemoveObstacle`, `NavObstacleComponent`).
   - `RecastTileCacheMeshProcessor` hardcodes `area=0, flag=1` with no area-modifier volumes (`NavModifierVolumeComponent`) or off-mesh links (`NavOffMeshLinkComponent`).
   - `DetourCrowd` is already linked via `3rdParty::recast` but unused (`INavCrowd`, `RecastNavCrowd`, `NavAgentComponent`).
3. **Incomplete editor authoring, debug visualization, and USD test coverage (Phase C)**:
   - `NavigationSubSystemConfig` lacks `buildBounds`, `maxSimplificationError`, streaming/query budgets, and `CommonPropertyKey` UI metadata.
   - `NavigationEditorService` rebuilds and hashes debug triangles every frame, cannot save `.navmesh` assets from the editor, and lacks a dockable reflected tools/telemetry panel (`EditorPanelProviderRegistry` + `ReflectedFormView`).
   - `NavigationRenderBridge` ignores per-category debug colors and computes bounds before applying its Y offset.
   - USD builder/editor tests lack `SKY_USD_TEST_NAVIGATION` round-trip coverage for `NavigationSubSystemConfig` and the new navigation components.

## What Changes

### Phase A — Correctness, Architecture Hardening & Wiring
- Fix `Octree::ForeachWithBoundTestWith` child AABB culling and add `Task::Wait()` (C++20 atomic wait) to replace global `TaskExecutor::Get()->WaitForAll()` in navigation builder and terrain rebuild.
- Eliminate Float32 tile voxel truncation by persisting exact `tileVoxels` and `maxTiles` in `NaviMeshBuildParams` (v2 codec with v1 backward compatibility) and using rounded integer voxel sizes.
- Register `"Navigation"` persistent schema + `collectAssetReferences` (`navMeshAsset` -> `"NaviMesh"`) in `RecastModule::RegisterMeta()` and matching `collectAssetReferences` in `Start()`.
- Filter `PhysicsSystem::GatherCollisionMeshes` to `BodyKind::Static`, triangulate static `Box`, `Sphere`, `Capsule`, `ConvexHull`, `HeightField`, and `Compound` shapes alongside `TriangleMesh`, and flip triangle winding on negative-determinant transforms.
- Fix raw `TriangleMesh` leak, make incremental `ApplyBuild` transactional (restoring removed tiles on error), pool `dtNavMeshQuery` instances safely for concurrent readers, add `END` enum sentinels (`NaviMeshExportMode::END`, `NaviQueryResult::END`), preserve caller output on failed `NaviMeshData::Load`, and implement `NavigationSystem::OnWorldReset` + provider cleanup on detach.
- Remove `friend class NavigationSystem` from `NaviMesh.h`, move `NavigationSubSystemConfig.h` under `plugins/recast/shared/include/recast/` so `RecastNavigation.Shared.Static` stops exposing `plugins/recast/include`, unify default agent/voxel constants, and clean dead navigation files/APIs.
- Harden `NaviMeshBuilder` (enum `END` check, workspace null/path-traversal check, `CollectAdditionalInputFiles` for `source.scene`, `generator->Wait()`), add `NavigationBuilderTest`, fix `TerrainNavRebuildCoordinator` border margin / `OnNavMeshChanged()` / exponential failure backoff, wire `TerrainNavigationBridge` in `TerrainSystem`, and add real Terrain + Collision -> Recast end-to-end integration tests.

### Phase B — Runtime Pathfinding Capabilities
- Extend `NaviMesh` & `RecastNaviMesh` with `FindNearestPoint`, `Raycast`, `FindRandomPoint`, `FindRandomPointAroundCircle`, and populated `NaviPathQueryParam` (`searchExtents`, `allowPartialPath`, `maxPoints`).
- Expose `dtTileCache` dynamic obstacles (`AddCylinderObstacle`, `AddBoxObstacle`, `RemoveObstacle`, `UpdateObstacles`) ticked by `NavigationSystem::Tick` and reflected `NavObstacleComponent`.
- Implement named navigation areas/flags (`NaviAreaType`, `NaviPolyFlags`), `NavModifierVolumeComponent`, and `NavOffMeshLinkComponent` wired through `RecastTileGenerator` (`rcMarkBoxArea`), `RecastTileCacheMeshProcessor`, and `RecastNaviMesh` persistence.
- Implement `INavCrowd` (`engine/navigation`), `RecastNavCrowd` (`dtCrowd`), and reflected `NavAgentComponent` synchronized on `NavigationSystem::Tick`.

### Phase C — Editor Workflow, Visualization & USD Coverage
- Expand `NavigationSubSystemConfig` with `buildBounds`, `maxSimplificationError`, streaming radii/budget, and query budget with full `CommonPropertyKey` metadata for `WorldConfigPanel`.
- Add monotonic `NaviMesh::GetRevision()` + `NaviMeshStats` + `NaviDebugDrawOptions`, cache debug geometry in `NavigationEditorService`, render categorized color-coded debug overlays (walkable areas, obstacles, off-mesh links, crowd agents), fix `NavigationRenderBridge` bounds calculation, add `Build & Save .navmesh` action, and register a dockable reflected `Navigation Tools` panel via `EditorPanelProviderRegistry` + `ReflectedFormView`.
- Add `SKY_USD_TEST_NAVIGATION` tests in `plugins/usd/builder` and `plugins/usd/editor`, write `docs/features/navigation-system-design.md`, and update `docs/features/world-subsystems.md`.

## Impact

- Preserves existing production module topology and manifests (`Navigation`, `RecastNavigation`, `SkyNavigation.Builder`, `RecastNavigation.Render.Static`, `RecastNavigation.Editor`, `NavigationTerrain`, `JoltPhysicsModule`).
- Adds new test targets (`NavigationBuilderTest`, `NavigationTerrainRecastTest`) and extends `CoreTest`, `NavigationTest`, `RecastModuleTest`, `RecastNavigationTest`, `RecastNavigation.RenderTest`, `RecastNavigation.EditorTest`, `NavigationTerrainTest`, `TerrainPluginTest`, and `SkyUsd.{Builder,Editor}Test`.
- No new third-party dependencies (`DetourCrowd` and `DetourTileCache` are already part of `3rdParty::recast`).
