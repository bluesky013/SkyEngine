---
title: "Navigation System Design"
description: "Architecture, baking, persistence, spatial queries, dynamic obstacles, areas/off-mesh links, DetourCrowd simulation, terrain bridge, and editor workflow."
updated: "2026-12-13"
---

## Module Layering

Navigation follows SkyEngine's strict `plugin -> engine` feature split:

| Target | Location | Dependencies | Responsibility |
| --- | --- | --- | --- |
| `Navigation` | `engine/navigation` | `Framework` | Engine interfaces (`INavigationSystem`, `INavCrowd`, `NaviMesh`, `NaviMeshGenerator`, `NaviQueryFilter`, `INaviGeometryProvider`), interface data (`NaviQueryTypes.h`, `NaviMeshTypes.h`, `NaviPath.h`, `NaviDebugGeometry.h`), `NaviMeshFactory` (`Singleton<T>`). |
| `RecastNavigation.Shared.Static` | `plugins/recast/shared` | `Navigation`, `Framework` | `NaviMeshData` binary codec (v1/v2), `NaviMeshSourceData`, `NavigationSubSystemConfig`, reflected component data & validators (`NavObstacleData`, `NavModifierVolumeData`, `NavOffMeshLinkData`, `NavAgentData`). Exposes only `shared/include` (never backend Recast headers). |
| `RecastNavigation.Runtime.Static` | `plugins/recast/runtime` | `Navigation`, `Framework`, `RecastNavigation.Shared.Static` | `NavigationSystem` world subsystem (streaming, async queries, modifiers, off-mesh links, crowd stepping) and World components (`NavObstacleComponent`, `NavModifierVolumeComponent`, `NavOffMeshLinkComponent`, `NavAgentComponent`). |
| `RecastNavigation.Static` | `plugins/recast` | `Navigation`, `Physics`, `RecastNavigation.Shared.Static`, `3rdParty::recast` | Recast/Detour backend (`RecastNaviMesh`, `RecastNaviMeshGenerator`, `RecastTileGenerator`, `RecastTileCacheMeshProcessor`, `RecastQueryFilter`, `RecastDebugDraw`, `RecastNavCrowd`). |
| `RecastNavigation` (MODULE) | `plugins/recast/RecastModule.cpp` | `RecastNavigation.Static`, `RecastNavigation.Runtime.Static` | Unique metadata owner (`RegisterMeta`): reflects shared schemas & components, registers `"Navigation"` persistent schema + `collectAssetReferences` (`navMeshAsset` -> `"NaviMesh"`), registers `NaviMesh` asset handler and runtime subsystem/factory. |
| `SkyNavigation.Builder` | `plugins/recast/builder` | `NavigationBuilder.Static` | Offline `.navmesh` asset builder (`NaviMeshBuilder`, built as a module only when `SKY_DEVELOP=ON` for `SandboxEditor`/`AssetTool`, never `Launcher`), supporting both legacy `.world` JSON and cooked `World` products (`.usda`/`.usd`), workspace path validation, `CollectAdditionalInputFiles` for `source.scene`, and symmetric `Init`/`Shutdown` builder registration. |
| `RecastNavigation.Render.Static` | `plugins/recast/render` | `Navigation`, `Aurora.Adaptor.Static` | Aurora translucent debug overlay consumer (`NavigationRenderBridge`) with configurable tint and slot retirement. |
| `RecastNavigation.Editor` | `plugins/recast/editor` | `RecastNavigation.Editor.Static` | `NavigationEditorService` (deferred build, build-and-save, revision-cached categorized overlays) + reflected dockable `Navigation Tools` panel (`EditorPanelProviderRegistry` + `ReflectedFormView`). |
| `NavigationTerrain` | `plugins/terrain/navigation` | `Navigation`, `Terrain`, `Framework` | `TerrainGeometryProvider`, `TerrainNavRebuildCoordinator`, and `TerrainNavigationBridge` (auto-wired by `TerrainSystem` when a `"Navigation"` subsystem is present). |

## Baking & Exact Tile Voxel Contract

- Defaults are unified under `sky::ai::NaviDefaults` (`cellSize = 0.25f`, `cellHeight = 0.25f`, `tileSize = 10.f`, `agentHeight = 2.0f`, `agentRadius = 0.5f`, `agentMaxSlope = 45.f`, `agentMaxClimb = 0.4f`, `maxTiles = 256`).
- `ComputeTileVoxels(tileSize, cellSize)` rounds `double(tileSize) / double(cellSize)` to an exact integer voxel width `[1, 255]`, preventing float32 truncation mismatches (e.g. `10.0f / 0.3f -> 33` voxels; `9.9f / 0.3f` never truncates to `32`).
- `PhysicsSystem::GatherCollisionMeshes` collects only static non-trigger bodies (`BodyKind::Static && !isTrigger`), triangulating `Box`, `Sphere`, `Capsule`, `ConvexHull`, `HeightField`, and `Compound` shapes alongside `TriangleMesh`. Negative-determinant transforms flip triangle winding in `RecastNaviMeshGenerator` to preserve outward normals.
- Incremental `RecastNaviMesh::ApplyBuild` snapshots compressed tile blobs before removal and rolls back to prior tiles if any replacement fails.

## Persistence Codec (v1 / v2)

- `NaviMeshData::Save` / `Load` validates `mode` as `uint32_t` strictly `< NaviMeshExportMode::END`, bounds tile count (<= 65,536), off-mesh link count (<= 65,536), and aggregate payload (<= 256 MiB) before allocation.
- v2 adds `params.tileVoxels`, `params.maxTiles`, and `offMeshLinks` while maintaining read compatibility with v1 payloads.
- Failed `Load` invalidates the archive without mutating the caller's existing `NaviMeshData`.
- `RecastModule::RegisterMeta` registers the `"Navigation"` persistent schema in `WorldSubSystemRegistry`, collecting `NavigationSubSystemConfig::navMeshAsset` into cooked `WorldAssetData::roots` (Content and USD pipelines).

## Runtime Gameplay Features

- **Extended Queries & Query Pooling**: `QueryPath` (configurable `searchExtents`, `allowPartialPath`, `maxPoints`), `FindNearestPoint`, `Raycast`, `FindRandomPoint`, and `FindRandomPointAroundCircle` run concurrently under `std::shared_lock<std::shared_mutex>` using a mutex-protected pool of initialized `dtNavMeshQuery` instances.
- **Dynamic Obstacles**: `dtTileCache` exposes `AddCylinderObstacle`, `AddBoxObstacle`, `RemoveObstacle`, and `UpdateObstacles` (ticked in `NavigationSystem::Tick`), synchronized automatically by `NavObstacleComponent`.
- **Areas, Modifier Volumes & Off-Mesh Links**: `NaviAreaType` (`Ground`, `Water`, `Road`, `Door`, `Grass`, `Jump`, `Blocked`, `END`) maps through `rcMarkBoxArea` during tile generation and `RecastTileCacheMeshProcessor` (`NaviPolyFlags`). `NavModifierVolumeComponent` and `NavOffMeshLinkComponent` register world-scoped modifiers and jump/climb connections cleanly.
- **DetourCrowd Simulation**: `RecastNavCrowd` (`INavCrowd`) wraps `dtCrowd`, binds safely via `NaviMesh::GetBackendOwner()` (no RTTI/`dynamic_cast`), steps in `NavigationSystem::Tick`, and drives `NavAgentComponent` actors with local RVO avoidance.

## Terrain Bridge & Editor Workflow

- `TerrainNavRebuildCoordinator` probes terrain LOD0 using the tile bounds expanded by Recast's `borderSize * cellSize`, notifies `INavigationSystem::OnNavMeshChanged()` upon successful rebuild, awaits only its own generator task (`Task::Wait()`) on shutdown, and applies exponential backoff on repeated consecutive failures.
- `NavigationEditorService` syncs authored `NavigationSubSystemConfig` from `WorldDesc` into the live `NaviMesh` before baking, caches categorized debug geometry (`navMesh`, `obstacles`, `offMeshLinks`, `crowdAgents`) by `NaviMesh::GetRevision()` and `NaviDebugDrawOptions`, submits color-coded translucent Aurora overlays (`"navigation.mesh"`, `"navigation.obstacles"`, `"navigation.links"`, `"navigation.agents"`), supports `Build`, `Build & Save Navigation Mesh` (writing the active scene path from `EditorWorldContext`, registering the `.navmesh` source in `AssetDataBase`, and publishing the official `Asset<NaviMesh>` product in `AssetManager`), `Clear Navigation Mesh`, and pairs with the reflected `Navigation Tools` dock panel (`EditorPanelProviderRegistry` + `ReflectedFormView`).
