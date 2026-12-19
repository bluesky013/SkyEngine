# aurora-renderer Specification

## Purpose

Define SkyEngine's Aurora foundation renderer architecture (`engine/aurora/{core,pipeline,adaptor,runtime,cook,editor}` and `assets/shaders/`, with zero `plugins/aurora` business plugin), split persistent/runtime reflection ownership, coordinator/worker Render ECS and one-way `RenderSceneBridge`, Animation-decoupled skeletal rendering (`ISkeletalRigSource`/`ISkeletalPoseSource`), ordered scene render stages with `ISceneRenderExtension` (lighting, shadows, GI, TSAA, Bloom, Refraction, and analytic Weather medium integration), and versioned runtime/cooked mesh, material, texture, LOD, and skin resources.

## Requirements

### Requirement: Aurora Foundation Layering & Split Persistent/Runtime Metadata Ownership

Aurora SHALL reside strictly as an engine foundation under `engine/aurora` (never `plugins/aurora`) with strict one-way target boundaries verified at CMake configure time: `Aurora.Renderer.Interface` (headers only, linking no implementations), `Aurora.Core.Static` (foundation renderer, coordinator, FrameGraph, resources — zero `Framework`, `Pipeline`, `Animation`, or plugin dependencies), `Aurora.Pipeline.Static` (scene passes, lighting, GI, TSAA, bloom, transparent/refraction — zero `Framework` or `Adaptor` dependencies), `Aurora.Assets.Static` (sole compilation owner of persistent asset/component schemas, codecs, pure material definitions, and handlers — zero `Adaptor`, `Pipeline`, `Cook`, `Editor`, or concrete RHI backend dependencies), `Aurora.Adaptor.Static` (`RendererHost`, `RenderSceneBridge`, `RenderSceneProxy`, `SceneAssetSource`, and World components — non-`IModule`, zero `Runtime` dependency), `Aurora.Cook` (`AuroraCook.Static`, `AuroraProcedural.Static`), and `Aurora.Render.Editor` (editor views, domain edit policy, and `Aurora.Editor.Mcp.Static` — zero `EditorShell` dependency). Reflection SHALL have two distinct non-idempotent single-registration owners without `Once`/`once_flag` guards: `Aurora.Metadata` registering persistent asset/data schemas and handlers for offline Cook and runtime, and `Aurora.Render` registering runtime component metadata, creators, and the process-wide `IRendererProvider` session (while defining DLL code remains process-resident).

#### Scenario: Offline World cook consumes Aurora.Metadata without loading Aurora.Render or creating a GPU Device

- **WHEN** `AssetTool` loads `Content.Builder.Module`, `Aurora.Metadata`, and `Aurora.Cook` to cook a World referencing Aurora components and meshes
- **THEN** persistent component schemas and asset codecs resolve from `Aurora.Assets.Static` / `Aurora.Metadata` with zero dependency on `Aurora.Adaptor.Static`, `Aurora.Pipeline.Static`, `Aurora.Render`, or any GPU `Device`

#### Scenario: Duplicate reflection owner or forbidden layering dependency is rejected

- **WHEN** a second module attempts to register an Aurora type UUID/name, or `Aurora.Core.Static` / `Aurora.Renderer.Interface` references `Framework`, `Animation`, or a plugin target
- **THEN** strict reflection registration fails on the duplicate owner and CMake target/source-ownership verification rejects the boundary violation

### Requirement: Render ECS, Coordinator/Worker Pipeline & One-Way RenderSceneBridge

Hosts SHALL obtain the single shared `IRenderer` / `Device` per process via `IRendererProvider` / `RendererHost`, interacting solely through owned, sequenced `FramePacket`s (`TrySubmit` returning `Accepted`/`Busy`/`Rejected` without mutating or losing commands on `Busy`). The dedicated coordinator thread SHALL own persistent Render ECS state with generation-qualified `Scene`/`Entity`/`View`/`Viewport` IDs, orthogonal source components (`RenderTransform`, `RenderVisibility`, `RenderMesh`, `RenderSkinning`, `RenderLight`, `SkinnedMesh`), and derived pools (`PreparedMesh`, `PreparedLight`), applying pre-validated component-level deltas before freezing immutable slices for adaptive chunked parallel `ScenePrepareScheduler` execution (`ResolveDefaultRendererWorkers` defaults + `--aurora-prepare-workers`/`--aurora-encode-workers`/`--aurora-transient-aliasing` CLI overrides, wakeup-driven backpressure, and `FrameCompleted` CPU/GPU/memory `FrameGraphTelemetry` with runtime `SetGpuProfilingEnabled`/`SetTransientAliasingMode`). `ResourceCatalog` and chunked `ResourceUploader` SHALL enforce exact-version residency (`Resident`/`InGraph`/`Unavailable`, `AdoptResident` only after verified upload receipts and GPU completion), `FrameComposer` SHALL sub-allocate dynamic uploads from shared coalesced transient pages and deduplicate native samplers per device epoch, and `RenderSceneBridge` + `RenderSceneProxy` SHALL one-way sync `StaticMeshComponent` (with optional slot-0 material override), `SkeletalMeshComponent`, `LodGroupComponent`, `CameraComponent`, `DirectLightComponent`/`PointLightComponent`/`SpotLightComponent`, and `EnvironmentComponent` incrementally without write-back while `SceneAssetSource::Refresh` incrementally evicts only changed product UUIDs via `AssetManager::ConsumeProductChanges`.

#### Scenario: Incremental transform/light update and targeted product hot-reload preserve untouched caches

- **WHEN** a bridged static-mesh Actor updates only its world transform while an unrelated asset product is republished in `AssetManager`
- **THEN** `RenderSceneBridge` emits only `SetRenderTransform` (invalidating only `PreparedMesh` without re-uploading geometry or touching `PreparedLight`), and `SceneAssetSource::Refresh` evicts only the affected asset and dependent material/skeletal tuples while in-flight frames pin their exact prior versions

#### Scenario: Multi-camera same-scene rendering and UI offscreen composition share one Frame RDG

- **WHEN** two independent `View`s observe the same `Scene` at different extents/cameras and a main window UI snapshot samples both offscreen `ViewOutput`s
- **THEN** `ScenePrepareScheduler` prepares the scene once, each `View` extracts independent visibility/LOD/constants, `FrameComposer` composes scene passes and UI sampling in one `FrozenFrameGraph` sharing the single `DeviceFrameContext`, and unavailable/zero-extent windows skip acquire without blocking offscreen or upload work

### Requirement: Zero-Dependency Skeletal Rendering via ISkeletalRigSource & ISkeletalPoseSource

Aurora SHALL NOT define `Skeleton` or `Bone` types, SHALL NOT create `aurora/animation`, and SHALL maintain zero dependency on `Animation` across `Aurora.Core.Static`, `Aurora.Assets.Static`, `Aurora.Adaptor.Static`, `Aurora.Metadata`, and `Aurora.Render`. `Aurora.Renderer.Interface` SHALL define consumer-owned `ISkeletalRigSource` and `ISkeletalPoseSource` (implemented by `Animation.World`), while `SkeletonAssetData` and `IAnimationSkeletonSource` service lifecycle belong exclusively to `Animation.Assets.Static` / `Animation.GraphAssets` / `Animation.World` (`Aurora.Render` neither publishes nor withdraws skeleton services). `Mesh` SHALL hold geometry and `JOINTS`/`WEIGHTS` (`<= 4` influences) without `Skeleton`/`Skin` references, `Skin` (`AuroraSkin`) SHALL hold immutable inverse-bind slots mapped to target bones at instance binding time, and `SceneRenderFeature` / `SceneTsaaRenderer` SHALL deduplicate per-frame GPU bone palette uploads across opaque, shadow, TSAA motion, and overlay-depth passes.

#### Scenario: Multi-instance shared mesh with distinct Skins and deduplicated palette uploads

- **WHEN** two skinned entities share one `Mesh` asset with different `Skin` bindings or poses across opaque, directional shadow, and TSAA motion passes
- **THEN** `RenderSceneBridge` reads validated poses through `ISkeletalPoseSource` (with zero Aurora -> Animation link), each entity retains isolated per-instance palettes and dynamic bounds without mutating shared `Mesh`/`Skin` data, and identical `RenderSkinningData*` palettes upload once per frame across all consuming passes

#### Scenario: Renderer initialization and shutdown remain independent of Animation.World

- **WHEN** `Aurora.Render` initializes, fails, retries, or shuts down while `Animation.World` is absent or independently active
- **THEN** `Aurora.Render` publishes and withdraws only its own renderer provider and never creates, alters, or withdraws `IAnimationSkeletonSource`

### Requirement: Ordered Scene Render Stages, Lighting, GI, TSAA, Bloom, Refraction & Extensions

`SceneRenderFeature` SHALL compose scene rendering from explicit tag-matched material techniques (`opaque`, `shadow`, and back-to-front `SceneTransparentRenderer` with HDR `RGBA16_SFLOAT` `SceneCopyPass` snapshots for refractive materials, never substituting implicit shaders), bounded direct lights and off-frustum-preserving D32 directional shadow maps, linear HDR color, and deterministic `(order, name)` `ISceneRenderExtension` stages registered via `SceneRenderExtensionSourceRegistry` (`LoadOp::LOAD` preservation on shared color/depth/temporal-response attachments, explicit `RequiresSampledDepth`, `SceneTemporalResponse`, pre-TSAA read-only `MeasureSceneColor` metering, and renderer-owned analytic `SceneHeightFog` / `SceneMediumLightingResources` per-view medium contracts with zero Weather plugin coupling). `SceneRenderFeature` SHALL cache per-shader material reflection slices and hoist pass-invariant binding groups, replace zero-draw clears with `ClearImagePass`, and support opt-in HDR features configured through reflected `EnvironmentComponent` / `SceneViewSettings`:
- **Dynamic Diffuse GI** (`SceneGiRenderer`/`SceneVctRenderer`): software triangle-visibility probe field, incremental VCT, and VCT-driven probe cache using unit-independent world-space transport, incremental BVH/GPU geometry uploads, single-pass 2-RT MRT probe integration, and accepted-only per-view history.
- **Native-Resolution TSAA** (`SceneTsaaRenderer`): unjittered-grid HDR reconstruction with deterministic jitter, rigid/skinned motion matched by full entity/submesh identity against the selected accepted parent, pre-exposure scaling, disocclusion/reactive masks, single-pass 2-RT MRT resolve, unsharpened history storage, `REJECTION_REASON` diagnostics + bounded `CollectImageStatistics`, and unjittered picking/editor selection overlays (`SceneHighlightRenderer`) excluded from history.
- **HDR Bloom & Tone Mapping** (`SceneBloomRenderer` / `BloomPass`, exposure modes, tone mapping) and physical atmosphere/sky/cloud-LUT `SceneEnvironmentRenderer` (with reduced-resolution 2-RT MRT volumetric transmittance/scattering).

#### Scenario: Ordered post-opaque extensions, refraction, GI, TSAA, and Bloom compose coherently in HDR

- **WHEN** an HDR `View` enables directional shadows, software GI, TSAA, Bloom, refractive transparent meshes, and multiple `ISceneRenderExtension`s (including weather medium fog and particles)
- **THEN** extensions execute in ascending `(order, name)` after opaque with `LoadOp::LOAD` and sampled depth as declared, refractive draws sample the clamped `RGBA16_SFLOAT` scene-color copy, `MeasureSceneColor` meters final pre-TSAA HDR without write access, TSAA resolves and advances accepted-only history prior to Bloom/exposure/tone mapping, and selection silhouettes render outside temporal history

#### Scenario: Invalid settings or rejected submissions preserve accepted GI/TSAA history

- **WHEN** a frame requests TSAA/Bloom/Refraction without HDR, supplies out-of-range/END enum values, attempts a destructive write to shared stage attachments, or fails submission before `OnFrameSubmitted`
- **THEN** validation rejects the frame explicitly before mutating accepted GI/TSAA history, jitter phase, or previous valid settings

### Requirement: Aurora Runtime Resources, Versioned Assets & Offline Aurora.Cook Pipeline

`Aurora.Core.Static` SHALL provide `RenderResource` wrappers (`StaticBuffer`, `DynamicBuffer` lock-stepped to in-flight frames, `TransientBuffer`, typed `VertexBuffer`/`IndexBuffer`/`UniformBuffer`/`StorageBuffer`, `FrameStagingBuffer`, GPU-only `Texture2D`/`Texture2DArray`/`Texture3D`/`TextureCube`/`TextureAtlas` delegating staging/UMA upload to RHI `Queue`), pure-wrapper `RenderGeometry` (owning `unique_ptr` streams and local `BoundingBoxSphere`), `Mesh` (`SubMesh` + delta `BlendShape`), `LodGroup` (screen-size threshold selection without `Framework`/`Uuid`), `BuiltinGeometry` (from `core/math` `GeometryGenerator`), `Material` (tagged `MaterialTechnique`s, `MaterialRenderState`, canonical `RgFieldType`-typed CPU properties and separate textures/samplers), and `MaterialInstance` (contiguous lazy-copy value overrides + sparse texture/sampler overrides, rejecting static shader-option overrides). `Aurora.Assets.Static` SHALL serialize versioned `ImageAssetData` (2D/2DArray/3D/Cube), `MeshAssetData` (geometry + material slots, no embedded Skin/Skeleton), `MaterialAssetData` (v4 with checked v3 alias migration), `MaterialInstanceAssetData`, `LodGroupAssetData`, and `Skin` — decoding into local candidates so version mismatches or malformed payloads fail cleanly without clobbering existing valid data — and `Aurora.Cook` (`AuroraCook.Static`, `AuroraProcedural.Static`) SHALL cook source meshes, `.skymesh` procedural recipes, `.skinrig` bindings, textures, and materials offline (publishing complete material slots and fallback dependencies) using `Aurora.Assets.Static` without linking `Aurora.Adaptor.Static`.

#### Scenario: Versioned asset load rejects malformed data without clobbering prior state

- **WHEN** `ImageAssetData::Load`, `MeshAssetData::Load`, `MaterialAssetData::Load`, or `LodGroupAssetData::Load` reads an unsupported version, oversized count, or non-finite threshold
- **THEN** the loader invalidates the archive with a diagnostic and preserves any pre-existing valid output object unmodified

#### Scenario: MaterialInstance sparse override isolates shared Material and validates against schema

- **WHEN** a `MaterialInstance` overrides a canonical property or texture while another instance shares the same `Material`, or attempts to override a Shader-local static option
- **THEN** valid overrides remain stored contiguously per instance without mutating the parent or sibling instances, and static option overrides are rejected explicitly before preparation
