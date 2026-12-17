# Design: Clean-Slate Particle System Architecture

## Architectural Layering & Module Ownership

Strictly complies with `AGENTS.md` (bottom-up dependency order, no new DLL modules required):
- `engine/particle/core` (`Particle`, STATIC, links `Core` ONLY):
  - Pure abstract simulation data, 96B `ParticleState`, strongly-typed 5-stage `*Op` structs + `ParticleOpPayload` (`std::variant`), 16B-aligned cross-platform GPU SSBO layouts (`GpuStageOp`, `GpuEmitterFrameHeader`, `Gpu*Params`), pure `CompileParticleSystem` + `RGBA32F` LUT baker, SoA `CpuParticlePool` + `EmitterRuntimeState`, stateless `ParticleKernels`, and pure runtime interfaces (`IParticleRenderSink`, `IParticleInputProvider`, `IParticleViewProvider`, `IParticleEventSink`, `IParticleGpuCapabilityProvider`, `ParticleRuntimeTelemetryRegistry`).
  - Zero `Framework`, zero `SerializationContext`, zero JSON, zero field-name strings, zero `Aurora`.
- `engine/particle/assets` (`Particle.Assets.Static` + `Particle.Assets`, links `Particle` + `Framework`):
  - Sole reflection metadata owner (`ParticleAssetsModule::RegisterMeta()`), acting as the Core-to-Framework Reflection & Asset Adaptor layer.
  - `reflection/`: Registers `ParticleState`, all enums (with `EnumRange` & exclusive `END`), `FloatParam`/`Vec3Param`/`ColorParam`, all 5-stage `*Op` structs (`VerifyAllMembersRegistered()`), `ParticleSystemDesc`, and binds them to `Singleton<ParticleOpCatalog>` (`OpCode <-> TypeUuid <-> ParticleStage <-> variant`).
  - `codec/`: Generic reflection-driven JSON serialization and incremental JSON patching (`ParticleReflectJson`), zero per-field hand-coded parsers.
  - `asset/`: Binary product codec (`ParticleEffectAssetData`, version 5 clean format), `ParticleWorldConfig`, `ParticlePreviewEffectRegistry`.
- `engine/particle/adaptor` (`Particle.Adaptor.Static` + `Particle.World`, links `Particle`, `Particle.Assets.Static`, `Framework`; no `Aurora`):
  - `ParticleComponent` (`userParamOverrides`, `soloEmitter`) and `ParticleSystem` (CPU `EmitterRunner` for all emitters, CPU/GPU split routing, Weather `IParticleInputProvider`, per-emitter runtime telemetry).
- `engine/particle/adaptor/render` (`Particle.Render.Static` + `Particle.Render`, links `Particle`, `Aurora.Core.Static`, `Aurora.Adaptor.Static`, `Framework`):
  - `GpuParticleSimulator` + Slang compute/indirect sprite shaders sharing exact 16B layouts verified against `core/ParticleGpuLayout.h`.
  - Hybrid `ParticleRenderFeature` + `ParticleRenderSource` handling CPU instance streams and GPU indirect draws in `POST_OPAQUE` with shared medium fog and TSAA reactive output.
- `engine/particle/builder` (`Particle.Builder.Static` + `Particle.Builder`):
  - Offline cook consuming `ParticleReflectJson` + `CompileParticleSystem` (no World/Render/Editor dependency).
- `engine/particle/editor` (`Particle.Editor.Static` + `Particle.Editor` + `Particle.Editor.Mcp.Static`):
  - `ParticleEditorView` binds System / Emitter / Stage Op directly to `ReflectedFormView` through `CommandService`.
  - `ParticleMcpProvider` derives `sky://particle/schema` via `McpSchemaBuilder` and performs stage/component edits via generic reflection JSON patching.

## Cross-Platform GPU SSBO/UBO Contract

- All GPU buffer structs consist solely of 16-byte aligned `float4`/`uint4`/`float4x4` slots (or verified 16-byte packed slots in `ParticleState`) with `static_assert(sizeof(T) % 16 == 0 && alignof(T) == 16 && std::is_trivially_copyable_v<T>)`.
- Variable-length per-emitter compiled streams:
  - `opStream`: `std::vector<GpuStageOp>` (16B/op: `opCode`, `flags`, `paramOffset`, `dynamicSlot`)
  - `paramArena`: `std::vector<Vector4>` (16B slots packed per op, no fixed 4/8 force/constraint cap; bounded by `MAX_PARTICLE_OPS_PER_EMITTER = 256`)
  - `lutAtlas`: `width = 64` texels x `rowCount` rows (`RGBA32F` on CPU / `StructuredBuffer<float4>` on GPU for zero image-layout transitions and bit-identical linear sampling)
  - `dynamicArena`: CPU-resolved per-frame `float4` array carrying `UserParameters`, `ParticleComponent` overrides, and `IParticleInputProvider` values so neither CPU nor GPU inner loops perform dynamic binding lookups.

## Unified Simulation-to-Render Decoupling & GPU RDG Pipeline

- Simulation (CPU or GPU) produces renderer-agnostic particle data streams only (`CpuParticleSimFrame` with dense `ParticleState[]` or `GpuParticleSimFrame` producing persistent `stateBuf + aliveBuf + counterBuf`); `Particle.World` performs zero billboard, velocity-stretch, or SubUV UV-rect math.
- Both CPU-simulated and GPU-simulated emitters converge onto the exact same `ParticleRenderDataBinding` (`StructuredBuffer<float4>` for 6×16B `ParticleState` + `StructuredBuffer<uint>` alive indirection + direct or indirect draw command), using Aurora `PassResourceBindings::Storage` + `RasterIndirectDraw`.
- Renderer attachments are reflected `ParticleRendererNode` (`std::variant<SpriteRendererConfig, MeshRendererConfig, RibbonRendererConfig>`) compiled into renderer-agnostic `CompiledRenderer` (type + resource UUIDs + variable-length 16B `paramBlock`), dispatched by `ParticleRenderFeature` to pluggable `IParticleRendererBackend` implementations:
  - `SpriteRendererBackend` (`ParticleSpritePass.h` + unified `ParticleSpriteRender.slang`) serving both CPU and GPU emitters with `MediumTransport` height fog and TSAA reactive output.
  - `RibbonRendererBackend` (`ParticleRibbonPass.h` + `ParticleRibbonRender.slang`) building curved, mitered 3D camera-facing trajectory ribbons per `(instanceId, seed)` with multi-viewport revision guards, width/alpha taper, `MediumTransport` fog, and TSAA reactive output. GPU-targeted emitters that attach a `RibbonRendererConfig` automatically fall back to CPU simulation with explicit telemetry `fallbackReason`.
- Persistent per-emitter GPU resources use **in-place `stateBuf` + ping-pong `aliveBuf[2]`** (saving 50% VRAM vs state ping-pong) plus `freeListBuf`, split `counterBuf` (32B atomic counters) and `indirectArgsBuf` (32B `CmdDispatch` at offset 0 + `CmdDrawLinear` at offset 16 to avoid RDG `STORAGE_WRITE` + `INDIRECT_ARGUMENT` pass hazards), `opStreamBuf`, `paramArenaBuf`, and `lutAtlasBuf`.
- Per-frame RDG passes: `InitFreeListCS (if reset/init) -> ParticleSpawnCS (direct) -> PrepareSimArgsCS (1 thread) -> ParticleSimulateCS (indirect dispatch) -> BuildDrawArgsCS (1 thread) -> Pluggable IParticleRendererBackend (POST_OPAQUE direct/indirect draw)`, with `sideEffect = true` on persistent state writes and automatic substepping when coalesced `dt > 0.034s`.
- `ParticleRenderSource` coalesces unconsumed GPU `spawnCount`, `dt`, `resetRequested`, and `simulate` across multiple main-thread `Submit()` ticks until `Append()` drains them, and suppresses replaying one-shot `resetRequested`/`spawnCount` on cached paused frames.
- Multi-view safety: `GpuParticleSimulator` tracks `lastSimulatedRevision` per `instanceId` so multi-viewport rendering simulates once per world revision and renders across all views.
- Zero-dt / paused frames skip compute passes and preserve current `aliveList` parity so frozen GPU particles render identically across settle frames.
- Missing GPU capabilities (`compute`, `storageBuffers`, `indirectDispatch`, `indirectDraw`) trigger explicit CPU fallback using the exact same `CompiledEmitterProgram` with observable telemetry (`actualSimTarget = CPU`, `fallbackReason`).
