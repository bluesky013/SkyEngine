# Upgrade Navigation System — Tasks

## Phase A — Core Fixes, Architecture Hardening & Wiring

- [x] A.1 Fix `Octree::ForeachWithBoundTestWith` child AABB culling (`engine/core/include/core/tree/OctTree.h`) and add unit tests in `CoreTest`
- [x] A.2 Add `Task::Wait()` (`engine/core/include/core/async/Task.h/.cpp`) using C++20 atomic wait
- [x] A.3 Clean `engine/navigation`: add `END` sentinels (`NaviMeshExportMode`, `NaviQueryResult`, `NaviAreaType`, `NaviObstacleShape`), remove `friend class NavigationSystem`, remove dead code (`PrepareForBuild`, `NaviLocation`, empty `.cpp` files, unused `TEST_FILES` glob), unify default constants, add `tileVoxels` & `maxTiles` to `NaviMeshBuildParams`, add `GetRevision()` & extended query/obstacle/crowd interfaces
- [x] A.4 Fix `plugins/recast/CMakeLists.txt` (`RecastNavigation.Shared.Static` stops exposing `plugins/recast/include`; move `NavigationSubSystemConfig.h` to `shared/include/recast/`)
- [x] A.5 Fix `NaviMeshAsset.cpp` (transactional `Load` never overwriting `*this` on failure, `uint32_t` enum range check `< END`, v2 codec with `tileVoxels`, `maxTiles`, `offMeshLinks` + v1 backward compat)
- [x] A.6 Register `"Navigation"` persistent schema + `collectAssetReferences` (`navMeshAsset` -> `"NaviMesh"`) and component metadata in `RecastModule.cpp`
- [x] A.7 Fix `RecastNaviMesh.cpp` & `RecastnaviMeshGenerator.cpp`: exact integer `tileVoxels` (fix float32 truncation), fix raw `TriangleMesh` leak on empty views, flip triangle winding on negative determinant, transactional incremental `ApplyBuild`, pooled thread-safe `dtNavMeshQuery`, multi-layer `maxTiles` check
- [x] A.8 Fix `PhysicsSystem::GatherCollisionMeshes` (`plugins/jolt/adaptor/src/PhysicsSystem.cpp`): static non-trigger bodies only + triangulate static `Box`, `Sphere`, `Capsule`, `ConvexHull`, `HeightField`, `Compound`
- [x] A.9 Fix `NavigationSystem.cpp`: implement `OnWorldReset`, clear `geometryProviders` on detach, apply expanded `NavigationSubSystemConfig` fields (`buildBounds`, `maxSimplificationError`, streaming/query budgets)
- [x] A.10 Harden `NaviMeshBuilder.cpp` (enum `END` check, workspace null & path-traversal validation, `CollectAdditionalInputFiles` for `source.scene`, `generator->Wait()`, support for both `.world` and cooked non-`.world`/USD scenes without dependency cycle, symmetric `Init`/`Shutdown` registration, `SKY_DEVELOP` module gating without `Launcher` dep, `JoltPhysicsModule` optional dependency in `modules_asset_tool.json`) and add `NavigationBuilderTest` + `test_module_configuration.py` coverage
- [x] A.11 Fix `TerrainNavRebuild.cpp` (border margin in `HasLod0Coverage`, `OnNavMeshChanged()`, exponential failure backoff, `inFlight->Wait()`), wire `TerrainNavigationBridge` in `TerrainSystem`, and add real Terrain + Collision -> Recast integration tests (`NavigationTerrainRecastTest`)
- [x] A.12 Collect subsystem asset references in `WorldSource.cpp` (`SaveWorldJson`) to match `WorldAsset.cpp`

## Phase B — Runtime Pathfinding Capabilities

- [x] B.1 Implement extended queries (`FindNearestPoint`, `Raycast`, `FindRandomPoint`, `FindRandomPointAroundCircle`) and `NaviPathQueryParam` (`searchExtents`, `allowPartialPath`, `maxPoints`) in `RecastNaviMesh`
- [x] B.2 Implement dynamic obstacles (`AddCylinderObstacle`, `AddBoxObstacle`, `RemoveObstacle`, `UpdateObstacles`) in `RecastNaviMesh`, tick `dtTileCache::update` in `NavigationSystem`, and add reflected `NavObstacleComponent`
- [x] B.3 Implement `NaviAreaType` / `NaviPolyFlags`, `rcMarkBoxArea` modifier volumes (`NavModifierVolumeComponent`), and off-mesh links (`NavOffMeshLinkComponent`) in `RecastTileGenerator`, `RecastTileCacheMeshProcessor`, `RecastNaviMesh`, and `NavigationSystem`
- [x] B.4 Implement `INavCrowd` / `RecastNavCrowd` (`dtCrowd`), wire into `NaviMeshFactory` & `NavigationSystem::Tick`, and add reflected `NavAgentComponent`
- [x] B.5 Add unit tests in `NavigationTest` and `RecastNavigationTest` covering extended queries, dynamic obstacles, area modifiers, off-mesh links, and crowd multi-agent simulation

## Phase C — Editor Workflow, Visualization & USD Coverage

- [x] C.1 Expand `NavigationSubSystemConfig` with `buildBounds`, `maxSimplificationError`, streaming/query budgets and full `CommonPropertyKey` UI metadata
- [x] C.2 Upgrade `NavigationRenderBridge` (fix bounds Y-offset, configurable tint) and `NavigationEditorService` (sync `WorldDesc` config before bake, revision-cached debug geometry, categorized multi-color debug overlays, drain generator on `Deactivate`, `Build & Save .navmesh` publishing real `EditorWorldContext` scene path + `AssetDataBase` registration + `AssetManager` product, and `Clear Navigation Mesh` action)
- [x] C.3 Add dockable reflected `Navigation Tools` panel (`EditorPanelProviderRegistry` + `ReflectedFormView` + `EditorActionRegistry`) in `RecastNavigation.Editor` and unit tests in `RecastNavigation.EditorTest` & `RecastNavigation.RenderTest`
- [x] C.4 Add `SKY_USD_TEST_NAVIGATION` tests in `plugins/usd/builder` and `plugins/usd/editor`
- [x] C.5 Author `docs/features/navigation-system-design.md` and update `docs/features/world-subsystems.md`

## Validation

- [x] V.1 Configure and build all affected targets cleanly (including `SandboxModule`, `SandboxEditor`, `AssetTool`, all test binaries)
- [x] V.2 Run all C++ test suites, Python CMake source ownership & module config tests, forbidden-construct audit, and `SandboxEditor.exe` Vulkan + DX12 smoke checks
