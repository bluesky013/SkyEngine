# Proposal: Clean-Slate Particle System Redesign (5-Stage Reflection, Variable-Length GPU SSBO, Multi-Emitter MCP & Aurora GPU Backend)

## Why

SkyEngine's initial `engine/particle` implementation coupled authoring data, runtime state, and simulation logic together and left multi-emitter particle systems poorly represented in MCP:
1. Flat `modules[]` collapsed Emitter lifecycle (`EmitterInit` / `EmitterUpdate`), `ParticleSpawn`, and `SolverUpdate` into a single array with a bloated `INITIALIZE` module and duplicated spawn fields.
2. String-keyed parameter lookups (`ParticleSchema.cpp`, `ParticleCompiler.cpp`), 600 lines of hand-coded RapidJSON parsing (`ParticleEffectSource.cpp`), and duplicated enum-to-string helpers violated SkyEngine's reflection single-source-of-truth principle and split authoring reflection into `ParticleEditorModule` (leaving `AssetTool`/Builder without reflection).
3. `ParticleCompiledModule` contained heap-allocated curves/gradients and hardcoded per-module fields evaluated inside a per-particle `switch`, preventing seamless GPU simulation.
4. `ParticleMcpProvider` only exposed a flat `sky://particle/schema` and whole-emitter replacement (`upsertEmitters`), lacking first-class multi-emitter topology, stage-level op orchestration, shared `UserParameters`, `enabled`/`solo` isolation, and per-emitter runtime telemetry.

Because v1 backward compatibility is explicitly dropped, we redesign `engine/particle` cleanly from first principles inspired by Unreal Niagara, Unity VFX Graph, Godot GPUParticles, and Frostbite/PopcornFX.

## What Changes

- **Pure Core Layer (`engine/particle/core` -> `Particle`, links `Core` ONLY, zero strings/reflection/Framework)**:
  - Unified 96-byte (6 x 16B) cross-platform GPU-aligned `ParticleState` as the sole built-in particle attribute structure.
  - Strongly-typed 5-stage authoring structs (`emitterInit`, `emitterUpdate`, `particleSpawn`, `solverUpdate`, `renderers`) with typed distributions (`FloatParam`, `Vec3Param`, `ColorParam`), system-level `UserParameters`, per-emitter `enabled`/`solo`/`simTarget`/`simSpace`/`capacity`, and `std::variant`-based `ParticleStageOpNode` (zero `dynamic_cast`, zero string lookups).
  - Cross-platform 16-byte aligned variable-length SSBO compilation contract (`GpuStageOp` stream + `float4 ParamArena` + per-frame `EmitterFrameHeader` & `float4 DynamicArena` + baked 2D `RGBA16F` `ParticleLutAtlas`) with no fixed force/constraint slot cap.
  - Pure mutable SoA `CpuParticlePool` + `EmitterRuntimeState` separated from stateless CPU stage kernels (`CpuEmitterRunner` + chunk-parallel `CpuParticleKernels` using shared stateless `PcgHash`).
- **Framework Reflection & Asset Adaptor (`engine/particle/assets` -> `Particle.Assets.Static` / `Particle.Assets`, sole metadata owner)**:
  - Unique reflection registration in `ParticleAssetsModule::RegisterMeta()` for `ParticleState`, all enums (with `EnumRange` & `END`), distributions, all 5-stage `*Op` structs (`VerifyAllMembersRegistered()`), `ParticleSystemDesc`, and telemetry views.
  - Thin cross-DLL `Singleton<ParticleOpCatalog>` mapping `ParticleOpCode <-> TypeUuid <-> ParticleStage <-> variant` with zero field-name string tables.
  - Generic reflection-driven JSON codec & JSON patcher (`ParticleReflectJson`) enforcing reflection `RANGE_MIN`/`RANGE_MAX` and `EnumRange` bounds.
  - Binary product codec (`ParticleSystemAssetData`) directly serializing compiled variable-length SSBO buffers + baked LUTs.
- **World Adaptor & Builder (`engine/particle/adaptor`, `engine/particle/builder`)**:
  - `ParticleSystem` runs CPU `EmitterRunner` for all emitters (including `UserParameters`, component `userParamOverrides`, `solo`, LOD, budget, and `Weather.Particle` `IParticleInputProvider`), routing CPU emitters to `CpuParticleKernels` and GPU emitters to lightweight `GpuEmitterDispatchCmd` frames, while publishing per-emitter runtime telemetry.
  - Updated `Weather.ParticleTest` and `WeatherPrecipitationAuthoringTest` to the new 5-stage API.
- **Editor & Multi-Emitter Reflection MCP (`engine/particle/editor`, `engine/particle/editor/mcp`)**:
  - Upgraded `ParticleEditorView` to `System -> Emitter (enabled/solo/simTarget) -> 5 Stages -> Ops` binding directly to `ReflectedFormView`.
  - Redesigned `ParticleMcpProvider` with 5 reflection-driven Resources (`sky://particle/schema` via `McpSchemaBuilder`, `sky://particle/systems`, `sky://particle/system/{assetUuid}`, `sky://particle/system/{assetUuid}/emitter/{emitterName}`, `sky://particle/runtime/world`) and 6 orthogonal Tools (`particle_system_inspect`, `particle_system_create`, `particle_system_edit`, `particle_emitter_edit_stage`, `particle_instance_edit`, `particle_create_texture`).
- **Aurora RDG GPU Compute & Indirect Draw Backend (`engine/particle/adaptor/render`)**:
  - Implemented `GpuParticleSimulator` with persistent AliveList Ping-Pong buffers (`particleStateBuf`, `freeListBuf`, `aliveListBuf[2]`, `counterIndirectBuf`, `opStreamBuf`, `paramArenaBuf`, `lutTexture`), 5-pass RDG compute + indirect sprite draw (`InitFreeListCS -> SpawnCS -> PrepareSimArgsCS -> SimulateCS -> BuildDrawArgsCS -> IndirectSpriteRender`), multi-view single-simulation guard, paused `dt == 0` retention, GPU warmup substeps, Slang/C++ layout verification, and explicit CPU fallback.

## Non-Goals

- Backward compatibility with v1 `.particle` JSON or binary product v1-v4 formats.
- Runtime dynamic HLSL/Slang node-graph code generation.
- Cross-emitter particle-to-particle event sub-spawning (extension hook `IParticleEventSink` is preserved, GPU event append buffer deferred).
- Mesh/Ribbon renderers and GPU sorting (enums and descriptors reserved).
