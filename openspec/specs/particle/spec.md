# particle Specification

## Purpose

Define SkyEngine's multi-emitter 5-stage particle subsystem architecture, 96-byte 16-byte-aligned `ParticleState`, pure-reflection asset/JSON/editor pipeline, variable-length cross-platform GPU SSBO/UBO compilation, stateless CPU kernels, sub-emitter event DAGs (`ON_BIRTH`, `ON_DEATH`, `ON_COLLIDE`), decoupled `IParticleRendererBackend` rendering (sprites with soft particles/custom-axis/emissive, CPU and GPU curved ribbons, and instanced 3D meshes), and Aurora RDG GPU Compute + Indirect Draw execution with explicit CPU fallback.

## Requirements

### Requirement: Clean-Slate 5-Stage Multi-Emitter Particle Model & Reflected Private Particle Attributes

`engine/particle/core` SHALL define a 96-byte 16-byte-aligned `ParticleState` struct as the sole built-in particle attribute layout and strongly-typed 5-stage authoring descriptors (`emitterInit`, `emitterUpdate`, `particleSpawn`, `solverUpdate`, `renderers`) with system-level `userParameters`, per-emitter `enabled`/`simTarget`/`simSpace`/`capacity`/`subEmitters`, and `std::variant`-based stage op nodes with zero field-name string tables, zero cross-subsystem Weather coupling, and zero `Framework` dependencies.

#### Scenario: Sole reflection registration validates all particle fields and drives JSON and Editor

- **WHEN** `ParticleAssetsModule::RegisterMeta()` registers `ParticleState`, enums (with `EnumRange` and `END`), distribution types, all 5-stage `*Op` structs (including `SpawnShapeRingOp` arc/distribution/curve radiusScale, `SpawnShapeTorusOp`, `InitVelocityTangentialOp`, `RadialSpringForceOp`, `SolveForcesOp` quadraticDrag, `FlickerOverLifeOp`, `SphereCollisionConstraintOp`), `SpriteRendererConfig` (with `CUSTOM_AXIS`, `emissiveScale`, `softParticles`), `RibbonRendererConfig` (with UV modes/taper/emissive), `MeshRendererConfig`, `ParticleSubEmitterRule`, and `ParticleSystemDesc`
- **THEN** every aggregate struct passes `VerifyAllMembersRegistered()`, generic reflection JSON encode/decode round-trips multi-emitter 5-stage `.particle` documents with enum/range validation, and `ParticleEditorView` binds selected objects directly to `ReflectedFormView` without hand-written per-field forms

### Requirement: Variable-Length Cross-Platform GPU-Aligned Compilation, Sub-Emitter DAGs & Decoupled Stateless Kernels

`CompileParticleSystem` SHALL lower any valid ordered stage op stack (with no fixed force/constraint cap, bounded only by safety limits) into cross-platform 16-byte-aligned `GpuStageOp` stream, `float4` `ParamArena`, `DynamicBindingTable` (including `emitterNormAge`-driven `CURVE_SCALAR` bindings), baked 2D LUT atlas (`W = 64`), and validated acyclic `subEmitters` DAGs (`ON_BIRTH`, `ON_DEATH`, `ON_COLLIDE`), and stateless CPU stage kernels (`ParticleKernels`) SHALL execute directly over those compiled blocks and SoA `CpuParticlePool`.

#### Scenario: Multi-force, integrator, over-life LUT, constraints, and sub-emitters simulate deterministically

- **WHEN** an emitter combines arbitrary `emitterInit`, `emitterUpdate` (rate + bursts advancing reliably across suppressed windows + `SpawnPerUnit`), `particleSpawn` (ring arc/uniform/sweep/torus + attributes + tangential/radial/cone/linear velocity + inherit emitter velocity), `solverUpdate` (multiple forces including `RadialSpringForceOp` + `SolveForcesOp` linear/quadratic drag + all 4 modifier modes `MULTIPLY_INITIAL`/`OVERRIDE`/`ADD`/`MULTIPLY_CURRENT` + `FlickerOverLifeOp` + `KillBox`/`KillSphere`/`PlanarCollision`/`SphereCollision`), and acyclic `subEmitters`
- **THEN** compilation produces valid 16B-aligned `opStream`, `paramArena`, and `lutAtlas` (rejecting cycles/self-loops), `ParticleKernels` simulates deterministically with `PcgHash`, `ParticleSystem` executes emitters in topological parent-before-child order with separate `maxParticles` (CPU) and `maxGpuParticles` (GPU) budgets plus `effectiveSpawnBudget`/`budgetStarved` telemetry, and `UserParameters` / component overrides resolve into `DynamicArena` without recompiling while asset `settings.lod` and world `ParticleWorldConfig` bounds govern distance LOD and culling

### Requirement: Decoupled Rendering & Aurora RDG GPU Compute Simulation with Explicit Fallback

`Particle.Render` SHALL decouple simulation from rendering via unified `ParticleRenderDataBinding` (`StructuredBuffer<float4>` for 6×16B `ParticleState` + `StructuredBuffer<uint>` for alive indirection + direct/indirect draw) and pluggable `IParticleRendererBackend` implementations (`SpriteRendererBackend` with `RequiresSampledDepth()` soft particles, `CUSTOM_AXIS`, and `emissiveScale`; `RibbonRendererBackend` supporting both CPU and GPU-compute curved 3D trails with UV stretch/tile/scroll and width/alpha taper; and `MeshRendererBackend` supporting instanced procedural primitives and `AuroraMesh` assets), and SHALL execute `SimTarget::GPU` emitters on Aurora RDG using global persistent pooled buffers (`statePool`, ping-pong `alivePool[2]`, `freePool`, `counterPool` 32B/slot, `indirectPool` 64B/slot for sprite+mesh args plus per-mesh indirect slots, `eventPool`, optional GPU ribbon trail pools, and shared `op/param/lut` program atlas) with wave-batched compute scheduling (`InitFreeList -> BeginStep -> Spawn -> SpawnFromEvents(Indirect/Direct) -> PrepareSimArgs -> Simulate(Indirect) -> BuildDrawArgs -> GPU Ribbon Prep/Build -> Pluggable RendererBackend`) once per world revision across views, coalescing unconsumed GPU bursts/dt/sub-emitter links across multi-tick frames while suppressing reset replay when paused, and falling back explicitly to CPU kernels when required GPU capabilities are unavailable or a GPU parent targets a CPU sub-emitter.

#### Scenario: GPU simulation, sub-emitters, GPU ribbon trails, soft particles, and 3D mesh particles compile across backends

- **WHEN** a multi-emitter system mixes `CPU` and `GPU` emitters with sprite, ribbon, and mesh renderers and `ON_BIRTH`/`ON_DEATH`/`ON_COLLIDE` sub-emitters
- **THEN** all raster (`ParticleSpriteRender`, `ParticleRibbonRender`, `ParticleMeshRender`) and compute (`ParticleInitFreeList`, `ParticleSpawn`, `ParticleSpawnFromEvents`, `ParticlePrepareArgs`, `ParticleSimulate`, `ParticleRibbonTrail`) Slang shaders compile cleanly across supported backends (`VULKAN`, `METAL`, `DX12`), renderers integrate shared medium fog and TSAA reactive output, GPU ribbon emitters run natively on GPU, and emitters lacking GPU support or targeting CPU sub-emitters fall back explicitly to CPU with observable telemetry (`actualSimTarget = CPU`, `fallbackReason`)
