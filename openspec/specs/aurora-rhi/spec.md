# aurora-rhi Specification

## Purpose

Define SkyEngine's Aurora RHI hardware abstraction across Vulkan, DX12, and Metal (`Aurora.RHI.Interface`, `Aurora.RHI.Static`, `Aurora.FrameBackend.Static`, and dynamically loaded `Aurora.Vulkan`/`Aurora.DX12`/`Aurora.Metal` backends under `namespace sky::aurora` with no GLES backend), split lease-based `DeviceFrameContext` and compatibility `DirectFrameContext` protocols, shader-reflection-derived layouts and `ResourceGroup` transactions, `FrozenFrameGraph` validation/aliasing/TBDR subpasses/GPU-driven indirect execution, and the Slang technique compilation and two-track `ShaderLocalCache` (DDC) vs packaged `PRODUCTS` v10 shader binary pipeline.

## Requirements

### Requirement: Multi-Backend RHI Core, Ownership Validation & Split Frame Contexts

`Aurora.RHI.Interface` and `Aurora.RHI.Static` SHALL unify all native GPU abstractions under `namespace sky::aurora` across Vulkan, DX12, and Metal (loaded dynamically by `Instance::Init`), with exclusive `END` sentinels on contiguous enums, zero `throw`/`try-catch`, and explicit `GetDevice()` ownership validation before any backend downcast (zero `dynamic_cast`). `Device` SHALL expose `GetAPI()`, `UpdateDeviceCaps()` (`DeviceFeature` defaulting all flags to `false`; `DeviceCapability` exposing `isUMA`, `clipSpaceYDown`, `minUniformBufferOffsetAlignment`, `supportsMemoryless`, `supportsTileLocalRead`, `supportsDepthTileLocalRead`, `maxTileColorBytesPerPixel`), `MAX_COLOR_ATTACHMENTS = 8`, `MAX_VERTEX_BINDINGS = 16`, `MAX_VIEWPORTS = 16` (asserted rather than clamped), `SKY_ENABLE_RESOURCE_NAME`-guarded debug labels, `Sampler::Descriptor` 3D defaults (`LINEAR` filtering, `maxLod = 1000.0f`, `REPEAT`), binary/timeline `Semaphore`s, checked `Fence` (`Query`/`TryReset`), checked `Queue::TrySubmit` (`Accepted`/`Rejected`/`Indeterminate`/`DeviceLost`), `CommandBuffer::PipelineBarrier` with stage-agnostic `AccessFlags` and `InferLayoutForAccess`, checked `SwapChain` surface/acquire/present retirement with caller-explicit layout transitions, and Vulkan 1.1+ physical-API/extension negotiation (`VulkanConfig.dynamicRendering` with RenderPass2 fallback). `Device::CreateFrameContext` SHALL return the lease-only `DeviceFrameContext` (`TryBeginSlot` -> `DeviceFrameLease` -> `Compile`/`Dispatch`/`TryCollect`/`Submit`/`DiscardUnsubmitted`/`PollCompleted`), while `Device::CreateDirectFrameContext` SHALL create the standalone compatibility `DirectFrameContext` (`TryBeginFrame`/`EndFrame`/`GetFrameFence`, draining `WaitIdle()` on destruction without allocating RDG pools).

#### Scenario: Cross-device object rejection and checked queue submission preflight

- **WHEN** a caller submits a `CommandBuffer`, `Semaphore`, or `ResourceGroup` belonging to a different `Device` (failing `GetDevice()` equality), or passes an invalid signal after a valid wait in `Queue::TrySubmit`
- **THEN** the backend rejects the request explicitly before any native queue wait/signal or downcast, preserving resource liveness and returning `Rejected` (or `DeviceLost`/`Indeterminate` on post-enqueue device removal) without throwing

#### Scenario: Split lease and direct frame-context protocols stay isolated

- **WHEN** a host creates a `DeviceFrameContext` with `inflightNum = 3` versus a standalone `DirectFrameContext`
- **THEN** `DeviceFrameContext` enforces explicit generation-qualified `DeviceFrameLease` slot isolation across all frame allocators and descriptors, while `DirectFrameContext` exposes only non-blocking `TryBeginFrame`/`EndFrame`/`GetFrameFence` (never switching protocol on fence query) and drains its queue on destruction

### Requirement: Shader-Derived Layouts, ResourceGroup Transactions & Backend Caches

RHI SHALL expose no standalone `PipelineLayout` or `ResourceGroupLayout` objects; each backend `Shader` SHALL derive native layouts (`VkDescriptorSetLayout`/`VkPipelineLayout`, DX12 root signatures distinguishing SRV/UAV/CBV, Metal `DirectArguments` per-stage addresses) and `BindingPlan` directly from validated stage artifacts, keeping logical sets `0..3` (`Global`/`Pass`/`Material`/`Batch`) independent of native indices and retaining layout ownership across `Shader` release. `ResourceGroup::CreateEncoder()` SHALL return a numeric `DescriptorEncoder` (`WriteBuffer`/`WriteImage`/`WriteSampler`/`End`, rejecting published snapshots), whereas `ResourceGroup::CreateParameterUpdate(ShaderParameterUpdateContext&)` SHALL return an atomic Name-first `ShaderParameterUpdate` (`WriteData`/`WriteBlock`/named resource writes sharing `ShaderParameterTransaction` and `UniformUploadPlan` with FrameGraph -> new immutable `ResourceGroup` via `GetResult()`, preserving prior version on any error). Explicit `Shader::Descriptor::bindingPolicies` SHALL govern `*_DYNAMIC` bindings with zero-range/alignment validation; DX12 SM6.6+ SHALL expose `DescriptorHeap` tier-2 bindless allocation (`BindDescriptorHeap`), `FrameObjectCache` SHALL bound cross-frame PSO/scope reuse outside mutexes with canonical `VulkanRenderPassCache` and `VulkanFramebufferCache` invalidation on `~VulkanImage()`, and `Queue::UploadBuffer`/`UploadImage` + `StagingBufferAllocator` SHALL encapsulate UMA vs staging transfer policy.

#### Scenario: Atomic named parameter transaction vs numeric native writer

- **WHEN** a `ShaderParameterUpdate` writes a `uint32_t` to a `FLOAT` field or omits a required active texture, versus a valid partial update on an existing snapshot
- **THEN** the invalid transaction fails `End()` without modifying the prior snapshot, the valid partial update publishes a new immutable `ResourceGroup` inheriting untouched values while keeping old GPU references alive until retirement, and `CreateEncoder()` rejects writing into that published snapshot

#### Scenario: Canonical render-pass and framebuffer cache eviction preserves in-flight frames

- **WHEN** `VulkanRenderPassCache` or `FrameObjectCache` evicts an entry or an imported `VulkanImage` is destroyed after prior frames retire
- **THEN** canonical render-pass identity prevents PSO orphaning on recreation, `~VulkanImage()` synchronously invalidates referencing `VulkanFramebufferCache` entries before destroying `VkImageView`/`VkImage`, and in-flight frames retain their pipelines and views until completion

### Requirement: FrozenFrameGraph Validation, GPU-Driven Indirect Passes & Parallel Encoding

`FrameGraphBuilder::Freeze()` SHALL produce a shared-ownership immutable `FrozenFrameGraph` with graph-identity-qualified `GraphImageHandle`/`GraphBufferHandle` (centralized limits `MAX_GRAPH_BUFFERS = 1024`, `MAX_GRAPH_IMAGES = 512`, `MAX_GRAPH_PASSES = 2048`, `MAX_GRAPH_EXPORTS = 512`), immutable `FrameBindingGroup`s, and typed passes (`BufferCopyPass`, `BufferImageCopyPass`, `ClearImagePass`, `FrameRasterPass` with `0..8` MRT `colors`/per-RT `BlendState`/`readOnly` co-sampled depth/MSAA color & `MINIMUM`/`MAXIMUM` D32 depth resolve/`inputAttachments`, `FrameComputePass`, and `FrameCustomPass`). `AnalyzeFrameGraph` SHALL enforce bounded semantic/expansion validation before culling, track exact buffer byte ranges and 2D image subresource/rect spans, support explicit backing state ledgers (`TrackResource`/`TrackOwnedResource`), and reject conflicting writable `STORAGE` hazards while allowing disjoint `INDIRECT` + read-only `STORAGE`/`UNIFORM` on one buffer. Feature-visible persistent `BufferPtr` imports and mutually exclusive direct vs indirect `RasterDraw` and `FrameComputePass` dispatch declarations SHALL lower to `vkCmd*Indirect`, DX12 `ExecuteIndirect` (with cached command signatures), and Metal indirect commands (returning `UNSUPPORTED` when required device features or async compute are unavailable), while preserving upstream initialization passes during dead-pass culling for `ComputeIndirectDispatch`. `Dispatch` SHALL validate the exact issued plan before backend downcast and execute parallel worker recording via `FrameEncodingDispatcher` (atomic work-pulling within `maxRecordingsPerSlot`, `SetEncodingWakeup` completion wakeups, per-encoding-session pool reset on cancel/retry, and sequential coordinator isolation for `FrameCustomPass`).

#### Scenario: GPU-driven indirect compute and indexed indirect raster synchronize and survive culling

- **WHEN** a graph clears a buffer, runs a `FrameComputePass` writing indirect arguments, and executes `ComputeIndirectDispatch` and an indirect `RasterDraw` referencing an imported persistent `BufferPtr`
- **THEN** `AnalyzeFrameGraph` retains the upstream clear and producer, transitions the argument buffer to indirect-read stage, lowers native indirect commands across Vulkan/DX12/Metal (or returns `UNSUPPORTED` if multi-draw is unavailable), and pins the imported buffer until GPU completion

#### Scenario: Parallel encode cancel/retry and custom pass isolation stay bounded

- **WHEN** a `parallelNum > 1` frame containing both heavy raster passes and a `FrameCustomPass` is compiled, dispatched, cancelled, and re-compiled on the same `(slot, generation)`
- **THEN** DX12 isolates `FrameCustomPass` onto coordinator boundary batches while raster batches encode in parallel across workers, cancellation drains all in-flight workers before reclaiming uncommitted descriptors/scratch, and `DEVICE_LOST` takes precedence over recoverable worker errors

### Requirement: Dual-Mode Transient Aliasing, TBDR RenderPassPlanner & FrameGraph Telemetry

`Aurora.FrameBackend.Static` SHALL execute pure backend-parameterized `RenderPassPlanner` after `AnalyzeFrameGraph` and before `FrameTransientPool::Acquire()` to perform dependency-respecting pass clustering, Attachment Union merging with tail MSAA resolve and `maxTileColorBytesPerPixel` budget splitting, transient dead-store `StoreOp::DONT_CARE` elision, and automatic `Memoryless` derivation (`ImageUsageFlagBit::TRANSIENT`, `0` DRAM bytes) when `supportsMemoryless` is true. `FrameSubpassChain` (`Append`/`Fetch`/`Fetch + Append`) SHALL emit slot-aligned tile subpasses on Vulkan RenderPass2, Vulkan `VK_KHR_dynamic_rendering_local_read`, and Apple Metal (`[[color(N)]]` programmable blending, lowering depth to `SAMPLED` since `supportsDepthTileLocalRead == false`) and automatically lower to split-pass `SAMPLED` + zero-copy transient Ping-Pong on non-TBDR backends. `FrameTransientPool` SHALL support runtime-switchable `TransientAliasingMode` (`OBJECT` standalone descriptor reuse vs `HEAP` default deterministic Size-Descending Best-Fit Gap `TransientHeapPlanner` over disjoint heap classes `BUFFER`/`TEXTURE_NON_RT`/`TEXTURE_RT_DS`/`TEXTURE_MSAA`), pinning pooled `TransientHeapBlock`s across in-flight leases, caching placed resources by `(offset, descriptor)` to preserve view/framebuffer cache hits, emitting explicit aliasing barriers (`VkMemoryBarrier2`, `D3D12_RESOURCE_BARRIER_TYPE_ALIASING`, `MTLFence`) and DX12 RT/DS metadata init before reuse. `DeviceFrameContext::SetGpuProfilingEnabled(bool)` SHALL toggle per-pass GPU timestamps dynamically, and `FrameCompletion` SHALL report `FrameGraphTelemetry` (pass/draw/barrier counts, encode parallelism, transient logical vs physical/memoryless bytes, merged subpasses, elided stores, upload pages, and cache stats).

#### Scenario: Unified FrameSubpassChain and RenderPassPlanner merge tile passes and elide DRAM stores

- **WHEN** a graph declares `[GBuffer -> IndependentCompute -> DeferredLighting(Fetch GBuffer)]` via `FrameSubpassChain`
- **THEN** `RenderPassPlanner` clusters `IndependentCompute` outside the raster chain, merges GBuffer and DeferredLighting into one `PlannedRenderPass` with `StoreOp::DONT_CARE` and auto-`Memoryless` GBuffer images on TBDR GPUs (Vulkan RenderPass2/Dynamic Rendering Local Read/Apple Metal), and lowers cleanly to split-pass `SAMPLED` on DX12/non-TBDR GPUs with bit-exact readbacks

#### Scenario: Switching transient aliasing between OBJECT and HEAP modes reduces physical memory safely

- **WHEN** non-overlapping transient targets of differing formats/extents execute in `OBJECT` mode versus `HEAP` mode across multiple in-flight frames
- **THEN** `OBJECT` mode allocates zero placement heaps while `HEAP` mode packs them into shared `TransientHeapBlock`s with physical bytes strictly below logical bytes, caches placed native images across steady-state frames, isolates concurrent in-flight blocks, and passes Vulkan/DX12 validation with zero errors

### Requirement: Slang Technique Compilation, Shared Declarations & Typed Variant Selection

Authoritative C++ shared `.h` declarations (`Global`/`Pass`/`Material`/`Batch` on sets `0..3`) SHALL export deterministically to version-controlled `assets/shaders/<owner>/.../*.slangh` without requiring Slang during C++ compilation, and modules SHALL register `.slang`/`.slangh`/companion `.slang.json` inventories once via `resources.json` using canonical domain-relative `ShaderRef` paths (rejecting case-only collisions and undeclared cross-owner includes). `ShaderCompilerSlang` SHALL compile directly to SPIR-V (Android Vulkan 1.1 `spirv_1_3` baseline), DXIL (reusing `${3RD_PATH}/dxcompiler` with no network fetch), and MSL (`SubpassInput<T>` reflected as `ShaderResourceType::INPUT_ATTACHMENT` / `ShaderNativeCategory::METAL_COLOR_ATTACHMENT`, compute `threadGroupSize`, and dual-mode `aurora/TileLocalRead.slangh`), emitting code and target ABI reflection atomically under one `ArtifactID`. Variant selection SHALL normalize canonical typed Vertex/Pipeline/Shader-local values via `ShaderVariantSchema` (up to `1024` entries / `32768` logical bits, independent of the legacy 128-bit helper) and `GlobalVariantLayout` (including `AURORA_TILE_LOCAL_READ` and `AURORA_TILE_DEPTH_LOCAL_READ`), preserving stage-scoped native specialization and rejecting unknown, duplicate, or cross-domain keys.

#### Scenario: Single Slang module compiles across targets with typed variants and SubpassInput

- **WHEN** a `.slang` shader using exported `.slangh` declarations, `<aurora/TileLocalRead.slangh>`, and >128-bit typed V/P/S selections compiles for SPIR-V, MSL, and DXIL
- **THEN** each target emits single-target code and ABI reflection bound to one `ArtifactID`, SPIR-V and MSL reflect `INPUT_ATTACHMENT` with `inputAttachmentIndex` (MSL via `[[color(N)]]`), and `UniformUploadPlan` encodes CPU-to-target differences while rejecting semantic mismatches

#### Scenario: Cross-domain variant override or undeclared cross-owner include fails closed

- **WHEN** a Material attempts to set a Pipeline/Vertex variant key, or a shader includes a `.slangh` outside its owner and declared dependencies
- **THEN** preparation/compilation fails explicitly with diagnostics before GPU execution without modifying prior valid state

### Requirement: Two-Track Shader Caching (ShaderLocalCache DDC vs Packaged PRODUCTS v10)

`Aurora.Core.Static` SHALL provide cross-DLL `Singleton<ShaderCacheService>` coordinating the L0 LRU RAM cache, O(1) in-memory parsed `PRODUCTS` indices, cached `variantBindings`, and optional host-configured `ShaderLocalCache` (remaining null in isolated tests until `ConfigureLocalCache` is called). `ShaderResources` SHALL explicitly separate `ShaderResourceMode::DEVELOPMENT` from `ShaderResourceMode::PRODUCTS`: in `DEVELOPMENT` (Desktop and Mobile `SKY_DEVELOP=1`), `ShaderResolver` SHALL probe **L0 RAM > L2 read-only `products` seed > L1 writable `ShaderLocalCache`** (`<localCache>/v1/<platform>-<target>/{meta,artifacts,blobs}`) keyed by per-shader observed dependency closure hashes (root source, companion, static `#include`/`import`, and compiler-observed dynamic dependencies), `TargetEnvironment`, and non-zero `ProducerIdentity`, completing warm hits and compatible native-specialization lookups with zero `IShaderCompiler::InspectVariants` calls, atomic lock-free writes, self-healing corrupt-entry eviction, and configurable LRU disk budgets (`512 MiB` desktop / `128 MiB` mobile). In `PRODUCTS` (publish `SKY_DEVELOP=0`), resolution SHALL read strictly from read-only `distribution.json` + `<target>/index.bin` (`ShaderCacheIndex::kFormatVersion == 10`) + `<target>/blobs/<artifactId>.bin` produced by OS-file-locked, batch-coalesced `ShaderCacheWriter` / `ShaderCookTool` without sources, compiler modules, or local DDC writes, failing closed on missing, corrupt, or incompatible artifacts.

#### Scenario: Warm restart hits ShaderLocalCache with zero Slang parses and self-heals corruption

- **WHEN** `SandboxEditor` or a mobile `SKY_DEVELOP=1` build restarts with unchanged shaders, or encounters a truncated file in `ShaderLocalCache`, or edits one sibling `.slang` file
- **THEN** unchanged shaders resolve across all scene/material/weather/particle/UI paths with zero `InspectVariants`/`Compile` calls, the edited shader recompiles without invalidating unrelated siblings, and any corrupt DDC file is evicted and rebuilt atomically

#### Scenario: Relocated publish build resolves strictly from PRODUCTS v10 without Slang

- **WHEN** a `SKY_DEVELOP=0` build runs without `assets/shaders/` or `Aurora.ShaderCompiler` against packaged `products/shaders/`
- **THEN** `index.bin` (v10) is decoded once into `ShaderCacheService` for O(1) lookup, all published selections load verified blobs without writes, and any unpublished selection or tampered `ArtifactID` fails explicitly
