## Why

Aurora's current Render ECS carries two competing scene representations and significant structural debt:

1. **Duplicate legacy ECS**: `aurora/scene/RenderScene` (`Bounds`/`WorldInfo`/`SkinnedMesh`), `SceneView`, `aurora/light/LocalLightSystem`, and `aurora/renderer/prepare/RenderObjectPrepare` are disconnected from `RendererRuntime` yet remain compiled and reflected.
2. **Monolithic fixed-6-pool "God Struct"**: `RenderEntityDesc` and `RenderDrawProperties` pack mesh bindings, material bindings, skinning, shadow flags, and light parameters into a single entity descriptor. Every entity in `CpuSceneStore` pre-allocates 6 fixed pools (`RenderTransform`, `RenderMeshBinding`, `RenderMaterialBinding`, `RenderVisibility`, `RenderProperties`, `RenderObjectData`). Lights carry empty mesh/material slots; meshes carry empty light structs; any new spatial render object cannot join as a first-class ECS archetype.
3. **Per-frame AoS row reconstruction and deep chunk copies**: `FrozenCpuFrame::Bind` walks `std::map<uint32_t, RenderEntityState>` and issues 6 `EntityRegistry::Get<T>()` lookups per entity to materialize `std::vector<FrozenEntityRow>` per system, and `FrozenPrepareExecutor::MakeChunk` deep-copies those rows (including `RenderObjectData staged`) per chunk.
4. **Full-entity overwrite commands**: `UpdateRenderEntity` forces `RenderSceneBridge` to re-send all fields even when only a transform, skinning pose, or light intensity changed, and `LodGroupComponent` is reflected but not wired into `RenderSceneBridge`.

## What Changes

- **Orthogonal Render ECS Archetypes & Incremental Commands**:
  - Replace the monolithic `RenderEntityDesc` / `UpdateRenderEntity` protocol with `CreateRenderEntity` (carrying optional archetype descriptors) plus component-level incremental commands (`SetRenderTransform`, `SetRenderVisibility`, `SetRenderMesh`, `RemoveRenderMesh`, `SetRenderSkinning`, `RemoveRenderSkinning`, `SetRenderLight`, `RemoveRenderLight`).
  - Split `CpuSceneStore` into orthogonal sparse-set source pools (`RenderTransform`, `RenderVisibility`, `RenderMesh`, `RenderSkinning`, `RenderLight`) and auto-managed archetype derived pools (`PreparedMesh`, `PreparedLight`). Replace `std::map` entity lookup with O(1) indexed slot + reverse `EntityId -> RenderEntityId` tables.
- **Zero-Copy Generic `FrozenCpuFrame` & Dirty-Only Staging**:
  - Add read-only `EntityRegistry::TryPool<T>() const` in Core ECS so hot-path views and read-only scans access sparse-set pools directly without empty-pool allocation or per-entity hash lookups.
  - Eliminate `FrozenEntityRow` and per-chunk row copying: `FrozenReadView` iterates frozen `SparseSet` slices directly; `FrozenWriteView<DerivedT, ...>` supports any registered derived component (including `Optional<T>` reads), stages only dirty/invalidated writes per chunk, and commits atomically on system success.
- **Parallel Archetype Prepare Systems**:
  - Split `PreparedScene` into independent `PrepareMeshes` (writing `PreparedMesh`) and `PrepareLights` (writing `PreparedLight`) systems that execute in parallel, followed by `ExtractView` reading both derived pools without cross-archetype branching.
- **Incremental `RenderSceneBridge` & `LodGroupComponent` Wiring**:
  - Diff per component in `RenderSceneBridge` to emit minimal incremental commands (`SetRenderTransform`, `SetRenderSkinning`, `SetRenderLight`, `SetRenderMesh`), and connect `LodGroupComponent` (resolving its loaded `LodGroupAsset` level-0 mesh).
  - Document the explicit Render ECS vs `ISceneRenderExtension` boundary for future archetypes (particles, terrain, vegetation, decals).
- **Dead Legacy Cleanup**:
  - Remove unused `aurora/scene/{RenderScene,SceneTypes,SceneView}`, `aurora/light/{LightSystem,LightShell,LightTypes}`, `RenderObjectPrepare`, `SceneCollectTest`, and dead reflection registrations in `AuroraReflection.cpp`.

## Capabilities

### Modified Capabilities

- `aurora-renderer`: Orthogonal Render ECS archetypes, component-level incremental commands, zero-copy generic frozen views, parallel Mesh/Light preparation, `LodGroupComponent` scene bridging, and removal of legacy `RenderScene` / `LocalLightSystem`.

## Impact

- `engine/core/include/core/ecs/EntityRegistry.h` (`TryPool<T>() const` helper)
- `engine/aurora/core/` (`RenderCommands.h`, `CpuSceneStore`, `FrozenCpuFrame`, `FrozenPrepareExecutor`, `PreparedScene`, `ResourceCatalog`, `RendererRuntime`, removal of legacy `scene/` and `light/` and `RenderObjectPrepare`)
- `engine/aurora/adaptor/` (`RenderSceneBridge`, `AuroraReflection`)
- Callers & tests across `engine/aurora/`, `engine/weather/`, `engine/sandbox/`, `plugins/recast/`
