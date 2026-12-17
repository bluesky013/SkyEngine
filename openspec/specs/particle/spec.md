# particle Specification

## Purpose

Define SkyEngine's multi-emitter 5-stage particle subsystem architecture, 96-byte 16-byte-aligned `ParticleState`, pure-reflection asset/JSON/editor pipeline, variable-length cross-platform GPU SSBO/UBO compilation, stateless CPU kernels, decoupled `IParticleRendererBackend` rendering (sprites and 3D curved ribbons), and Aurora RDG GPU Compute + Indirect Draw execution with explicit CPU fallback.

## Requirements

### Requirement: Clean-Slate 5-Stage Multi-Emitter Particle Model & Reflected Private Particle Attributes

`engine/particle/core` SHALL define a 96-byte 16-byte-aligned `ParticleState` struct as the sole built-in particle attribute layout and strongly-typed 5-stage authoring descriptors (`emitterInit`, `emitterUpdate`, `particleSpawn`, `solverUpdate`, `renderers`) with system-level `userParameters`, per-emitter `enabled`/`simTarget`/`simSpace`/`capacity`, and `std::variant`-based stage op nodes with zero field-name string tables, zero cross-subsystem Weather coupling, and zero `Framework` dependencies.

#### Scenario: Sole reflection registration validates all particle fields and drives JSON and Editor

- **WHEN** `ParticleAssetsModule::RegisterMeta()` registers `ParticleState`, enums (with `EnumRange` and `END`), distribution types, all 5-stage `*Op` structs, and `ParticleSystemDesc`
- **THEN** every aggregate struct passes `VerifyAllMembersRegistered()`, generic reflection JSON encode/decode round-trips multi-emitter 5-stage `.particle` documents with enum/range validation, and `ParticleEditorView` binds selected objects directly to `ReflectedFormView` without hand-written per-field forms

### Requirement: Variable-Length Cross-Platform GPU-Aligned Compilation & Decoupled Stateless Kernels

`CompileParticleSystem` SHALL lower any valid ordered stage op stack (with no fixed force/constraint cap, bounded only by safety limits) into cross-platform 16-byte-aligned `GpuStageOp` stream, `float4` `ParamArena`, `DynamicBindingTable`, and baked 2D LUT atlas (`W = 64`), and stateless CPU stage kernels (`ParticleKernels`) SHALL execute directly over those compiled blocks and SoA `CpuParticlePool`.

#### Scenario: Multi-force, integrator, over-life LUT, and 3D constraints simulate deterministically

- **WHEN** an emitter combines arbitrary `emitterInit`, `emitterUpdate` (rate + multiple bursts + `SpawnPerUnit`), `particleSpawn` (shape + attributes + velocity + inherit emitter velocity), and `solverUpdate` (multiple forces + `SolveForcesOp` + `SizeOverLife`/`ColorOverLife` preserving `initialSize`/`initialColor` + `KillBox`/`KillSphere`/`PlanarCollision`)
- **THEN** compilation produces valid 16B-aligned `opStream`, `paramArena`, and `lutAtlas`, `ParticleKernels` simulates deterministically with `PcgHash`, and `UserParameters` / component overrides resolve into `DynamicArena` without recompiling while asset `settings.lod` and world `ParticleWorldConfig` bounds govern distance LOD and culling

### Requirement: Decoupled Rendering & Aurora RDG GPU Compute Simulation with Explicit Fallback

`Particle.Render` SHALL decouple simulation from rendering via unified `ParticleRenderDataBinding` (`StructuredBuffer<float4>` for 6×16B `ParticleState` + `StructuredBuffer<uint>` for alive indirection + direct/indirect draw) and pluggable `IParticleRendererBackend` implementations (`SpriteRendererBackend` with unified `ParticleSpriteRender.slang`, and `RibbonRendererBackend` with curved 3D camera-facing `ParticleRibbonRender.slang`), and SHALL execute `SimTarget::GPU` emitters on Aurora RDG using persistent in-place `stateBuf` + ping-pong `aliveBuf[2]` + `freeListBuf` + split `counterBuf` (32B) and `indirectArgsBuf` (32B) + `opStreamBuf` + `paramArenaBuf` + `lutAtlasBuf`, scheduling `InitFreeList -> Spawn -> PrepareSimArgs -> Simulate(Indirect) -> BuildDrawArgs -> Pluggable RendererBackend` once per world revision across views, coalescing unconsumed GPU bursts/dt across multi-tick frames while suppressing reset replay when paused, and falling back explicitly to CPU kernels when required GPU capabilities are unavailable or a renderer requires CPU trajectory history.

#### Scenario: GPU simulation and ribbon trails match C++ layout contracts and fall back cleanly when unsupported

- **WHEN** a multi-emitter system mixes `CPU` sprite/ribbon emitters and `GPU` sprite emitters
- **THEN** unified sprite, ribbon, and GPU compute Slang shaders compile cleanly across supported backends (`VULKAN`, `METAL`, `DX12`), sprite and ribbon emitters render with shared medium fog and TSAA reactive output, and emitters lacking GPU compute/indirect support or requiring CPU ribbon trajectory history fall back to CPU simulation with observable telemetry (`actualSimTarget = CPU`, `fallbackReason`)
