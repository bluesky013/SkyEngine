## Context

`CpuSceneStore` already uses `sky::EntityRegistry` (`SparseSet<T>`), `CompileDependencyPlan` (`SystemDesc`/`AccessDesc`), and a single-writer coordinator (`CpuRenderCoordinator`) with freeze leases and retirement gates. However, the original implementation treated the ECS as a fixed 6-component table around one monolithic `RenderEntityDesc`, rebuilt AoS `FrozenEntityRow` vectors at every `Bind()` and copied them per chunk, and kept an obsolete `aurora::RenderScene` + `LocalLightSystem` alongside it.

## Goals / Non-Goals

### Goals
- **True orthogonal archetypes**: Mesh entities carry `RenderMesh` (+ optional `RenderSkinning`) and derived `PreparedMesh`; Light entities carry `RenderLight` and derived `PreparedLight`; shared spatial components (`RenderTransform`, `RenderVisibility`) are shared across all archetypes without cross-contamination.
- **Component-level incremental commands**: `CreateRenderEntity` atomically initializes an entity with optional archetype payloads; `SetRenderTransform`, `SetRenderVisibility`, `SetRenderMesh`/`RemoveRenderMesh`, `SetRenderSkinning`/`RemoveRenderSkinning`, `SetRenderLight`/`RemoveRenderLight` mutate individual components with strict per-entity monotonic revisions and targeted derived invalidation.
- **Zero-copy frozen iteration & dirty-only staging**: Remove `FrozenEntityRow` completely. Iterate frozen `SparseSet` dense arrays directly by `[offset, offset + count)` slices; stage only dirty/invalidated derived writes per chunk and commit atomically on system completion.
- **Generic derived component extensibility**: `FrozenWriteView<DerivedT, ...>` works for any registered derived pool (`PreparedMesh`, `PreparedLight`, and future `PreparedParticleEmitter`, `PreparedTerrainChunk`, etc.) without hardcoding a single `RenderObjectData` type.
- **Explicit ECS vs SceneExtension boundary**:
  - **Render ECS first-class archetypes**: spatial, cullable, multi-view, or resource-subscribed scene objects (`RenderMesh`, `RenderLight`, future `RenderParticleEmitter`, `RenderTerrainChunk`, `RenderInstancedBatch`, `RenderDecal`). For particles, emitters (not individual particles) belong in Render ECS while per-particle SoA/GPU state stays in the particle backend.
  - **Scene Extensions (`ISceneRenderExtension` / `FrameExtensionPayload`)**: scene/view-global pipeline settings and passes without per-entity bounds (`Environment`, `Weather`, UI/Editor overlays, post-processing).
- **Remove legacy duplication**: Delete unused `aurora/scene/*`, `aurora/light/*`, `RenderObjectPrepare.*`, `SceneCollectTest.cpp`, and dead reflection registrations.

### Non-Goals
- Migrating `ParticleRenderSource` emitter proxies into Render ECS in this change (scheduled as a follow-up once core Render ECS lands).
- Multi-mesh runtime LOD blending or screen-size hysteresis for `LodGroupAsset` beyond level-0 bridge resolution.

## Decisions

### 1. Component Taxonomy & Automatic Derived Lifecycle
- **Shared source components** (created on `CreateRenderEntity`):
  - `RenderTransform { Matrix4 world; uint64_t revision; }`
  - `RenderVisibility { uint64_t mask; uint64_t tags; uint64_t temporalReset; uint64_t revision; }`
- **Archetype source components** (attached on demand):
  - `RenderMesh { RenderResourceBinding mesh; RenderResourceBinding material; uint32_t subMesh; bool castShadow; bool receiveShadow; uint64_t revision; }`
  - `RenderSkinning { std::shared_ptr<const RenderSkinningData> data; uint64_t revision; }`
  - `RenderLight { RenderLightDesc value; uint64_t revision; }`
- **Derived components** (auto-created/removed in lockstep with owning source component):
  - `PreparedMesh` exists iff `RenderMesh` exists. Invalidated on `SetRenderTransform`, `SetRenderVisibility`, `SetRenderMesh`, `SetRenderSkinning`, `RemoveRenderSkinning`.
  - `PreparedLight` exists iff `RenderLight` exists. Invalidated on `SetRenderTransform`, `SetRenderVisibility`, `SetRenderLight`.
- **Validation**:
  - `SetRenderTransform` / `CreateRenderEntity` validates finite affine matrix.
  - `SetRenderLight` / `CreateRenderEntity` validates finite non-negative color/intensity/range, valid `RenderLightKind`/`RenderLightUnit`, finite direction, valid cone angles.
  - `SetRenderSkinning` / `CreateRenderEntity` validates `RenderSkinningData` invariants (nonzero keys, even matrix count <= 512, finite matrices, finite bounds); mesh-to-skin product equality (`mesh.resource.product == skin.binding.mesh`) is enforced whenever both are present.

### 2. O(1) Scene Entity Table & Zero-Copy `FrozenCpuFrame`
- `CpuSceneState` stores:
  - `std::vector<RenderEntitySlot> entitySlots` indexed by `RenderEntityId.index` (`id`, `entity`, `revision`, `alive`)
  - `std::vector<RenderEntityId> entityToExternal` indexed by `GetEntityIndex(EntityId)`
- `EntityRegistry::TryPool<T>() const` resolves component pools once before iterating a frozen slice so `FrozenReadView::ForEach` / `FrozenWriteView::Visit` perform direct O(1) sparse-set lookups per entity without per-entity pool hash lookups or empty-pool allocation.
- `FrozenCpuFrame::Bind(SystemDesc)` validates all declared component accesses against the registered source/derived type table without copying any entity rows.
- `FrozenPrepareExecutor::MakeChunk(context, range, scratchBytes)` slices the same frozen scene binding by setting `range = {first, count}` with zero row copies.
- `FrozenWriteView<DerivedT, Reads...>` supports `Optional<T>` read qualifiers (passing `const T *`) and appends dirty writes to a per-context type-erased `StagedDerivedWrites<DerivedT>`. `Publish()` commits staged entries into `SparseSet<DerivedT>` only when the entire system (all chunks) succeeds; any failure discards all staged writes.
- `FrozenPrepareContext::Defer(...)` checks chunk ownership in O(log N) over the sorted entity slice `[offset, offset + count)` and validates commands via the shared `IsValidRenderEntityCommand` helper.

### 3. Parallel Prepare DAG
- `BuildPreparedSceneProgram` declares per scene:
  - `PrepareMeshes`: reads `RenderTransform`, `RenderVisibility`, `RenderMesh`, `RenderSkinning`; writes `PreparedMesh` (element-wise chunked over `PreparedMesh` dense pool).
  - `PrepareLights`: reads `RenderTransform`, `RenderVisibility`, `RenderLight`; writes `PreparedLight` (element-wise chunked over `PreparedLight` dense pool).
  - Because they write disjoint derived pools, `CompileDependencyPlan` schedules them in parallel.
- `ExtractView` (one per active View, parallel across views) declares `READ(PreparedMesh, PreparedLight)` and emits `DRAW` / `SHADOW_CASTER` / `GEOMETRY` from `PreparedMesh` and `LIGHT` / `SCENE_LIGHT` from `PreparedLight`.

### 4. Incremental `RenderSceneBridge` & `LodGroupComponent`
- Each bridge slot caches its last-sent `world`, `visibility`, `mesh`, `skinning`, `light`.
- On subsequent frames, `RenderSceneBridge::Append` emits only changed component commands (`SetRenderTransform`, `SetRenderVisibility`, `SetRenderMesh`, `SetRenderSkinning`, `RemoveRenderSkinning`, `SetRenderLight`), advancing a single monotonic per-slot `revision`.
- `LodGroupComponent` resolves its loaded `LodGroupAsset` level-0 mesh UUID via `ISceneResourceSource::ResolveMesh` with the component's `castShadow`/`receiveShadow` flags.
