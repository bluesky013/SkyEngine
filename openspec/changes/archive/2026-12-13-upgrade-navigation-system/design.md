# Navigation System Overhaul Design

## Architecture & Layering

Production module boundaries strictly follow `AGENTS.md`:

- **`engine/core`**:
  - `Octree::ForeachWithBoundTestWith`: compute each child node's AABB (`origin +/- node.ext * 0.25f`) and call `BoundTraits::Intersect(childBounds, bounds)` before recursing; keep root bounds unchecked so elements straddling or exceeding the root remain reachable.
  - `Task::Wait()`: C++20 `std::atomic_bool::wait(false, std::memory_order_acquire)` woken by `isDone.notify_all()` in `Task::StartAsync()` completion callback — zero allocation, exception-free, safe for concurrent waiters.
- **`engine/navigation` (`Navigation`, links `Framework` only)**:
  - Pure interfaces (`INavigationSystem`, `INavCrowd`, `NaviMesh`, `NaviMeshGenerator`, `NaviQueryFilter`, `INaviGeometryProvider`, `INaviGeometrySink`) and interface-referenced data (`NaviMeshTypes.h`, `NaviQueryTypes.h`, `NaviPath.h`, `NaviDebugGeometry.h`, `NaviMeshFactory.h`).
  - `NaviMesh` removes `friend class NavigationSystem` in favor of public `AttachToWorld(World &, INavigationSystem *)` / `DetachFromWorld(World &)`.
  - `NaviMeshFactory::Impl` adds `virtual INavCrowd *CreateCrowd() { return nullptr; }` (default nullptr for lightweight test doubles).
  - Unified default constants in `NaviDefaults`: `CELL_SIZE = 0.25f`, `CELL_HEIGHT = 0.25f`, `TILE_SIZE = 10.f`, `AGENT_HEIGHT = 2.0f`, `AGENT_RADIUS = 0.5f`, `AGENT_MAX_SLOPE = 45.f`, `AGENT_MAX_CLIMB = 0.4f`, `MAX_TILES = 256`, `MAX_SIMPLIFICATION_ERROR = 1.3f`.
  - Continuous enums carry exclusive `END` sentinels (`NaviMeshExportMode::END`, `NaviQueryResult::END`, `NaviAreaType::END`, `NaviObstacleShape::END`).
- **`plugins/recast`**:
  - `RecastNavigation.Shared.Static` (`PUBLIC_INC shared/include` ONLY): owns `NaviMeshAsset` (binary codec v1/v2), `NaviMeshSourceData`, `NavigationSubSystemConfig` (at `shared/include/recast/NavigationSubSystemConfig.h` — same `<recast/NavigationSubSystemConfig.h>` include path without leaking `plugins/recast/include`), and reflected component data (`NavObstacleData`, `NavModifierVolumeData`, `NavOffMeshLinkData`, `NavAgentData`) with strict validation and `CommonPropertyKey` UI metadata.
  - `RecastNavigation.Runtime.Static`: owns `NavigationSystem` and World components (`NavObstacleComponent`, `NavModifierVolumeComponent`, `NavOffMeshLinkComponent`, `NavAgentComponent`), linking only `Navigation`, `Framework`, `RecastNavigation.Shared.Static`.
  - `RecastNavigation.Static`: owns Recast/Detour backend (`RecastNaviMesh`, `RecastNaviMeshGenerator`, `RecastTileGenerator`, `RecastTileCacheMeshProcessor`, `RecastQueryFilter`, `RecastDebugDraw`, `RecastNavCrowd`).
  - `RecastNavigation` (`RecastModule.cpp`): unique metadata owner (`RegisterMeta`) registering types, enum ranges, persistent component data types, `WorldSubSystemRegistry::RegisterPersistentSchema("Navigation", ...)` with `collectAssetReferences` (`navMeshAsset` -> `"NaviMesh"`), and `AssetManager::RegisterAssetHandler<NaviMesh>()`.
- **`plugins/jolt/adaptor`**:
  - `PhysicsSystem::GatherCollisionMeshes` emits static bodies (`body->GetKind() == BodyKind::Static && !body->GetData().isTrigger`) and converts static primitive shapes (`Box`, `Sphere`, `Capsule`, `ConvexHull`, `HeightField`, `Compound`) to world-ready `TriangleMesh` instances (reusing cached/generated geometry per gather call) alongside `TriangleMesh`.
- **`plugins/terrain`**:
  - `TerrainNavRebuildCoordinator` expands `HasLod0Coverage` by `borderSize * cellSize`, notifies `INavigationSystem::OnNavMeshChanged()` after successful incremental rebuild, uses `inFlight->Wait()` on shutdown, and applies exponential retry backoff starting on consecutive failure #2.
  - `TerrainSystem` links `NavigationTerrain` (which only depends on `Navigation` + `Terrain` + `Framework`) and lazily attaches `TerrainNavigationBridge` when a `"Navigation"` world subsystem is present, updating the rebuild coordinator on `TerrainSystem::Tick`.

## Key Technical Decisions

### 1. Exact Tile Voxel Width & Codec Versioning
- `NaviMeshBuildParams` adds `int32_t tileVoxels = 0` and `uint32_t maxTiles = NaviDefaults::MAX_TILES`.
- `RecastNaviMeshGenerator::Setup` computes `config.tileSize = std::max(1, static_cast<int>(std::lround(resolution.tileSize / config.cs)))` (clamped to `[1, 255]`), sets `buildParams.tileVoxels = config.tileSize`, `buildParams.resolution.tileSize = static_cast<float>(config.tileSize) * config.cs`, and `buildParams.maxTiles = navMesh->GetMaxTiles()`.
- `RecastNaviMesh::InitTileCache` uses `params.tileVoxels > 0 ? params.tileVoxels : static_cast<int>(std::lround(resolution.tileSize / resolution.cellSize))` and compares integer `tileVoxels` (with tolerance on float `tileSize`) in `ApplyBuild`.
- `NaviMeshData` binary codec supports `version == 1` (legacy read) and `version == 2` (adds `tileVoxels`, `maxTiles`, and `offMeshLinks`). Failed `Load` invalidates the archive and leaves `*this` completely untouched. `mode` is decoded as `uint32_t` and range-checked `< static_cast<uint32_t>(NaviMeshExportMode::END)` before casting.

### 2. Concurrent Query Pooling & Transactional Incremental ApplyBuild
- `RecastNaviMesh` maintains a small mutex-protected freelist of `std::unique_ptr<dtNavMeshQuery>` (bound to a `meshGeneration` counter). Readers borrow a query object (or allocate if pool empty), run concurrently under `std::shared_lock<std::shared_mutex>`, and return it to the pool. `ResetNavMesh()` increments `meshGeneration` and clears the pool under `std::unique_lock`.
- `RecastNaviMesh::ApplyBuild` (incremental path) snapshots removed tiles' compressed bytes from `dtTileCache` before removal; if any new tile fails `AddTileUnlocked`, it removes partially added new tiles and restores the backed-up compressed tiles so the mesh never ends up missing tiles.

### 3. Areas, Flags, Off-Mesh Links, Obstacles & Crowd
- `NaviAreaType`: `Ground = 0`, `Water = 1`, `Road = 2`, `Door = 3`, `Grass = 4`, `Jump = 5`, `Blocked = 6`, `END`.
  - During `RecastTileGenerator::CreateCompactHeightField` / after `ErodeWalkableArea`, overlapping `NaviModifierVolume`s are applied with `rcMarkBoxArea` (mapping `Blocked -> RC_NULL_AREA (0)`, `Ground -> RC_WALKABLE_AREA (63)`, `1..5 -> 1..5`) before `rcBuildHeightfieldLayers`.
  - `RecastTileCacheMeshProcessor::process` maps `DT_TILECACHE_WALKABLE_AREA -> Ground (0) / NAVI_FLAG_WALK`, `Water -> NAVI_FLAG_SWIM`, `Road/Grass -> NAVI_FLAG_WALK`, `Door -> NAVI_FLAG_WALK | NAVI_FLAG_DOOR`, `Jump -> NAVI_FLAG_JUMP`, and populates `params->offMeshCon*` from off-mesh links overlapping the tile AABB!
- `RecastNaviMesh` exposes `AddCylinderObstacle`, `AddBoxObstacle`, `RemoveObstacle`, and `UpdateObstacles` (driving `dtTileCache::update(0, navMesh, &upToDate)` and bumping `revision` whenever any tile rebuilds).
- `RecastNavCrowd` wraps `dtCrowd`, initialized against `RecastNaviMesh`'s `dtNavMesh` when `NavigationSystem::Tick(dt)` runs (and re-initialized safely whenever `NaviMesh::GetRevision()` indicates a full rebuild/reset). `NavAgentComponent` registers its crowd agent on attach/tick, pushes target changes, and writes simulated world positions back to `TransformComponent`.

### 4. Editor Workflow & Categorized Revision-Cached Visualization
- `NavigationEditorService` tracks `(lastWorld, lastRevision, lastOptionsHash, lastOverlayDataRevision)` and only rebuilds `NaviDebugGeometry` when state changes.
- `NavigationRenderBridge` fixes `bounds` initialization after applying `+0.02f` Y offset, supports configurable tint (`SetTint`), gates replacement on `meshUploadPending` cleared by `ResourceStateChanged` (`RESIDENT`/`FAILED`/`CANCELLED`) so live overlays never release an in-flight upload, and preserves Aurora's `EntityDestroyed` slot retirement contract.
- `NavigationEditorService` registers `"navigation.mesh"` (walkable mesh, green) plus optional overlay layers (`"navigation.obstacles"` red-orange, `"navigation.links"` cyan, `"navigation.agents"` blue) controlled by `NaviDebugDrawOptions`.
- `NavigationToolsPanelProvider` registers via `EditorPanelProviderRegistry` using `ReflectedFormView` bound to a reflected `NavigationToolsViewData` struct (status, revision, tile/poly/obstacle/link/agent stats, debug toggles, export mode, and save path) — zero hand-drawn config forms. Actions (`navigation.build`, `navigation.save`, `navigation.debug`) register via `EditorActionRegistry`.
