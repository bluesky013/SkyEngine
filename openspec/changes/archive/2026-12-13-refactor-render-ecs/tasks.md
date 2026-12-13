## 1. Core ECS & Protocol
- [x] 1.1 Add read-only `EntityRegistry::TryPool<T>() const` in `engine/core/include/core/ecs/EntityRegistry.h`
- [x] 1.2 Replace monolithic `RenderEntityDesc`/`UpdateRenderEntity` and `RenderPointLight` with orthogonal `RenderVisibilityDesc`, `RenderMeshDesc`, `RenderLightDesc`, `CreateRenderEntity`, and component-level `SetRender*`/`RemoveRender*` commands in `RenderCommands.h` and `DeferredSceneCommands.h`

## 2. Render ECS Storage & Zero-Copy Prepare
- [x] 2.1 Refactor `CpuSceneStore` to O(1) slot/reverse tables, orthogonal source pools (`RenderTransform`, `RenderVisibility`, `RenderMesh`, `RenderSkinning`, `RenderLight`), and lockstep derived pools (`PreparedMesh`, `PreparedLight`)
- [x] 2.2 Refactor `FrozenCpuFrame` and `FrozenPrepareExecutor` to eliminate `FrozenEntityRow` and per-chunk row copies, support generic `FrozenWriteView<DerivedT, ...>` + `Optional<T>` reads, O(log N) `Defer` chunk checks, and dirty-only atomic staging/publish
- [x] 2.3 Split `PreparedScene` into parallel `PrepareMeshes` and `PrepareLights` systems plus parallel `ExtractViewMeshes` and `ExtractViewLights`
- [x] 2.4 Update `ResourceCatalog` and `RendererRuntime` to subscribe only to `RenderMesh` entities and collect `RenderSkinning` directly from its sparse-set pool

## 3. Bridge, Legacy Cleanup & Callers
- [x] 3.1 Refactor `RenderSceneBridge` to emit component-level incremental commands and wire `LodGroupComponent`
- [x] 3.2 Remove obsolete `aurora/scene/*`, `aurora/light/*`, `RenderObjectPrepare.*`, `SceneCollectTest.cpp`, and dead `AuroraReflection` registrations
- [x] 3.3 Migrate all renderer, adaptor, pipeline, sandbox, weather, and recast callers/tests to the new Render ECS API and add targeted tests for incremental commands, parallel Mesh/Light prepare, zero-copy chunking, and `LodGroupComponent`

## 4. Verification
- [x] 4.1 Build all affected Core, Aurora, Weather, Sandbox, and Recast targets
- [x] 4.2 Run unit, coordinator, prepare, runtime, adaptor, pipeline, weather, recast, editor, and Metal hardware tests
