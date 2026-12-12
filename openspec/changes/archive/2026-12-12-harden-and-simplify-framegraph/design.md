## Context

SkyEngine2's FrameGraph spans `engine/aurora/rhi/interface`, `engine/aurora/rhi/common`, three GPU backends (`vulkan`, `dx12`, `metal`), `engine/aurora/core/src/renderer/graph`, and consumers like `SceneRenderFeature`. A strict code audit (post-TSAA commit `8cbcb07d`) identified Critical/High correctness bugs, cross-backend behavioral drift, per-frame GPU/CPU object churn, and ~1,200–1,500 LOC of dead or triplicated code.

This change ("Change 1") hardens correctness, fixes hot-path waste, and removes structural duplication without changing module ownership, CMake targets, or deferrable feature scope (MRT, heap aliasing, and async compute stay in Change 2/3).

## Goals / Non-Goals

- **Goals**:
  1. Eliminate all Critical/High FrameGraph correctness bugs across RDG analysis, Core composition, `rhi/common`, Vulkan, DX12, and Metal.
  2. Enforce strict cross-backend parity on resource validation, scissor fallback, dynamic storage bindings, lease retry/cancel/error propagation, and GPU profiling readback.
  3. Remove per-frame GPU/CPU allocation churn (samplers, query pools, capability probes, lock-held 128-entry PSO cache, transient end-of-frame `GENERAL`/`COMMON` stalls).
  4. Consolidate duplicated compiler/dispatcher/validation plumbing and retire zero-production-caller legacy wrappers.
- **Non-Goals**:
  - Adding MRT, stencil, read-only depth, `ClearImage`/Blit, push constants, or bindless descriptors (Change 2).
  - Replacing per-`Upload()` transient buffers with a linear GPU sub-allocator or splitting `SceneRenderFeature` / `IRenderFeature.h` (Change 2).
  - Implementing real heap memory aliasing (`vkBindImageMemory` / `CreatePlacedResource` / `MTLHeap`) or multi-queue Async Compute (Change 3).
  - Adding new CMake targets or moving directories.

## Decisions

### 1. Correctness & Cross-Backend Parity Fixes

- **DX12 MSAA color resolve**: Store `DXGI_FORMAT format` on `D3D12ColorResolveStep` derived from `data.images[pass.color.index].descriptor.format` and pass it to `ResolveSubresource` instead of hardcoded `DXGI_FORMAT_R8G8B8A8_UNORM`.
- **DX12 aliased transient barriers**: Never push two `Transition` barriers for the same `(resource, subresource)` into one `task.before` vector. When an aliased backing changes logical owner while remaining in a non-`COMMON` state `S`, emit either a split barrier batch (`task.beforeAliasing` flushed before `task.before`) or a `D3D12_RESOURCE_BARRIER_TYPE_ALIASING` / UAV barrier matching D3D12 validation rules.
- **DX12 `LoadOp::DONT_CARE` & `ImageWriteBarrier`**:
  - In `PrepareRasterScope`, emit `DiscardResource` on `LoadOp::DONT_CARE` when `!imageReady[physical][subresource]`, and mark `imageReady[physical][subresource] = true` once the raster scope runs so subsequent partial copies never wipe rendered pixels.
  - Expand `ImageWriteBarrier` to iterate all subresources in `range`, returning a small vector of post-discard transitions rather than a single `std::optional` for `baseLayer/baseLevel` only.
- **Transient `Finish()` elision & DX12 `ImageLayout::GENERAL`**:
  - Keep `ImageLayout::GENERAL` mapped to `D3D12_RESOURCE_STATE_COMMON` in `D3D12FrameCompiler::ImageState()` because Aurora uses `ImageLayout::GENERAL` as the universal neutral inter-frame layout for both UAV and non-UAV offscreen outputs (while intra-pass `STORAGE` uses still transition to `D3D12_RESOURCE_STATE_UNORDERED_ACCESS`).
  - Skip end-of-frame `Finish()` transitions for `transient` images and buffers in both Vulkan and DX12, eliminating `VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT` stalls and DCC/HTILE decompression on discarded transients.
  - Record each pooled transient backing's last GPU layout/state on its `FrameTransientPool` entry (reset to `UNDEFINED`/`COMMON` on creation) and commit it only on `SubmissionAccepted` so the next frame's first barrier transitions accurately from the actual retained native state.
- **Imported vs transient validation parity (`FrameGraphAnalysis`)**:
  - Verify `buffer.size == buffer.buffer->GetSize()` for imported buffers and verify imported image `descriptor` matches `image.image->GetDescriptor()` (extent, format, mipLevels, arrayLayers, sampleCount, usage) inside `AnalyzeFrameGraph` (running backing parity after graph-topology/dataflow diagnostics so undefined-export errors retain precedence, while running format-vs-usage, cube-map, and `arrayLayers` checks on both imported and transient images in `ValidateResources`).
  - Populate `MetalImage::RebindBorrowed` descriptor/pixelFormat from `MetalSwapChain` so Metal swapchain images satisfy descriptor and `TRANSFER_DST` usage validation identically to Vulkan and DX12.
  - Check `TRANSFER_SRC`/`TRANSFER_DST` and buffer usage flags across `BufferCopyPass`, `BufferImageCopyPass`, and `CollectDraw`; permit `BGRA8_UNORM`/`BGRA8_SRGB` in `BufferImageCopyPass`, `ResolveInitializedImageContents`, and `ResolveRasterImageView`.
- **Compute indirect dispatch & intra-pass hazard checks**:
  - `ComputeIndirectDispatch` cannot guarantee nonzero dispatch dimensions at compile time: set `access.preservesPreviousWrites = true` so `CullPasses()` preserves upstream clear/initialization passes instead of culling them, while keeping declared `WRITE` outputs valid for downstream reads/exports.
  - Replace `ValidatePassKinds`'s coarse single-kind-per-buffer check with explicit hazard detection: allow disjoint `INDIRECT` + read-only `STORAGE`/`UNIFORM` (and disjoint `UNIFORM` + read-only `STORAGE`) on one buffer, reject writable `STORAGE` combined with another buffer state, and reject overlapping writable `STORAGE` accesses within the same Compute/Raster pass (while `FrameCustomPass` retains repeated declarations for callback-managed barriers).
  - Fix `ValidateFrameFormatFeatures` with null/bounds guards (including out-of-range `raster->color`), include `FrameCustomPass`, cover `D32` (keeping `RGBA16_SFLOAT` exempt per mandatory 16-bit float filtering across Vulkan/DX12/Metal), and avoid false cross-product rejection when `NEAREST` + `LINEAR` samplers coexist in the same stage.
- **Scissor, dynamic storage, enum bounds, and no-exception hygiene**:
  - Normalize zero-extent scissor identically across Vulkan/DX12/Metal: `if (!scissor.extent.width || !scissor.extent.height) scissor = {{0, 0}, extent};`.
  - Align raster `STORAGE_BUFFER_DYNAMIC` support across all three backends (explicit `UNSUPPORTED` in `FrameGraphAnalysis` / `ValidateFrameShader` until all backends implement it, preventing silent omission on Metal).
  - Add exclusive `END` sentinels to `CopyBufferState`, `ImageCopyDirection`, `DepthResolveMode`, `FrameBufferKind` (closing the hole at `2`), `FrameBufferUseKind`, and `FrameImageUseKind`; replace business-enum upper bounds.
  - Remove throwing `std::map::at()` in `FrameFeatureRegistry` (and actually erase retired tombstones once refcount drops) and unchecked `std::get` in `PreparedRaster.cpp:240`.
  - Fix `PassResourceBindings::ApplyTransaction` to consult `reflection.declaredBlocks` when falling back to `reflection.declarations`.
  - Key `SceneRenderFeature`'s `overlay.depth` `"shadow"` draw lookup by full `(RenderEntityRef, subMesh)` (or ordered draw index per entity) so multi-submesh entities preserve every submesh.
  - Preserve `SKY_ENABLE_RESOURCE_NAME` debug names in `FrameGraphBuilder` (copying into stable owned storage or keeping non-owning literal/name string safely) instead of zeroing `descriptor.name`.

### 2. Unified Lease Retry, Cancel, and Parallel Encoding Architecture (`core/async`, `rhi/common`, `vulkan`, `dx12`, `core/renderer`)

- **Atomic work-pulling & bounded wakeup (`ThreadPool::ScheduleBatch` + `FrameEncodingDispatcher`)**:
  - Add `ThreadPool::ScheduleBatch(std::span<ThreadTask>)` to enqueue a batch across worker queues with one bounded `wakeup.Signal(min(count, threadCount))` syscall (also adopted by `TaskDispatcher::Submit()` for root nodes), eliminating N-syscall semaphore storms and post-batch empty-spin wakeups.
  - Replace `TaskDispatcher` and `std::future` inside `FrameEncodingDispatcher` with an atomic work-pulling `FrameEncodingBatch` (`nextItem`, `remainingWorkers`, `done`, `cancelled`, `onComplete`) that dispatches at most `min(itemCount, workerCount)` inline-captured worker jobs, eliminating per-frame DAG heap allocations and `LOCAL_QUEUE_CAPACITY` hard ceilings.
- **DX12 shared allocator per `(slot, worker)`, coarse batching & `const` parallel encode**:
  - Add a `sharedAllocator` mode to `D3D12CommandPool` (used by `D3D12DeviceFrameContext` worker partitions and dedicated per-slot `coordinatorPartitions`, preserving per-buffer allocators for legacy direct `CommandPool` callers). Each `(slot, worker)` partition owns at most one lazily-created `ID3D12CommandAllocator` reset once per encoding session.
  - Partition `D3D12FrameEncoder::tasks` into at most `min(tasks, maxRecordings, workers * 2)` weight-balanced contiguous `D3D12RecordBatch` ranges (with adaptive raster draw chunking via `AdaptiveDrawChunkSize` and inline fast path when `batches.size() <= 1` or total weight `< 32`).
  - Split `D3D12FrameEncoder::Encode` into `EncodeParallelBatch(...) const noexcept` and `EncodeSerial(...) const noexcept` (returning `std::optional<FrameError>` directly and deleting mutable `encodeError`), and track per-command-list descriptor heaps, raster scope, PSO, root signatures, and primitive topology to eliminate redundant state rebinds.
- **Vulkan adaptive chunking, mixed inline/secondary & `TRANSIENT` pools**:
  - Replace fixed 32-draw `AppendVulkanDrawChunks` with whole-frame `PlanVulkanDrawChunks`: passes with `< 32` draws stay inline in the primary command buffer (supported in both `VulkanRenderPassEncoder` and `VulkanDynamicRenderingEncoder`), heavy passes scale chunk sizes proportionally within `maxRecordingsPerSlot` (never failing large scenes with `OUT_OF_MEMORY`), and frames with `<= 1` secondary task take the inline primary fast path.
  - Create Vulkan worker secondary pools with `VK_COMMAND_POOL_CREATE_TRANSIENT_BIT` (omitting unused `VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT`), deduplicate consecutive `vkCmdBindPipeline` calls in `EncodeVulkanDraws`, and align post-barrier GPU timestamp placement across Vulkan Dynamic Rendering, Vulkan RenderPass, and DX12.
- **Event-driven coordinator wakeup (`DeviceFrameContext` -> `CpuRenderCoordinator`)**:
  - Add `DeviceFrameContext::SetEncodingWakeup(std::function<void()>)` and `FramePacketQueue::Wake()` so async worker completion wakes `CpuRenderCoordinator::Run()` immediately (avoiding 1–15ms `WaitPopFor` polling stalls) and prioritizes `Pump()` / `SubmitEncodedFrames()` before starting the next packet's CPU prepare (while preserving full accepted-packet draining on `Close()`).
- **Lease retry / cancel / error FSM**:
  - Replace `partition.generation != lease.generation` with a monotonically increasing `encodingSessionId` per `Dispatch` so retrying on the same `(slot, generation)` resets worker command pools cleanly.
  - Move `Compile()` transaction lifecycle (`ValidateCompileLease` → `BeginCompileTransaction` → `CompileGraph` → `RollbackCompileTransaction` on error/cancel/discard → `ReservePlan`) into `BackendFrameContext::Compile()`.
  - Make `slot.issued` semantics uniform across serial and parallel paths, validate lease & terminal state in `Cancel()`, return `FrameErrorCode::DEVICE_LOST` when `TrySubmit` rejects with `GpuErrorCode::DEVICE_LOST`, and lift DX12's whole-frame `coordinatorOnly` trigger for `FrameComputePass` (keeping `FrameCustomPass` coordinator-only).

### 3. Cache & Per-Frame GPU Object Hygiene

- **Native Sampler Cache**: Add a bounded LRU `Sampler` cache (`FrameSamplerCache`, keyed by canonical `Sampler::Descriptor` + `Device*` + `deviceEpoch`, capacity `1024`) on `FrameComposer` / `RendererRuntime` so `SceneRenderFeature::BindSceneMaterial` reuses native samplers instead of calling `device.CreateSampler` per draw call.
- **`FrameObjectCache` upgrade**: Replace `std::list` linear scan (cap 128) + lock-held factory compilation with an `unordered_map` + intrusive/list LRU (default capacity `2048`), pre-hashed compact pipeline key without per-lookup `std::string`/`std::vector` heap copies, and compile outside the map lock (using in-flight dedup or optimistic insert).
- **Vulkan RenderPass / Framebuffer / View / Descriptor hygiene**:
  - Replace `VulkanRenderPassCache`'s monotonic `nextIdentity++` with a canonical content hash so evicting and recreating an identical render pass never orphans PSOs.
  - Batch `vkUpdateDescriptorSets` per descriptor set rather than per binding.
  - Cache immutable device capabilities (`depthResolve`, `MULTISAMPLE_QUALITY_LEVELS`, physical device image format properties) once during `Device::Init`.
  - Move `VkQueryPool` (adding `VK_QUERY_RESULT_WAIT_BIT` on readback) and `ID3D12QueryHeap` + readback buffer into per-slot persistent storage instead of allocating every frame; align timestamp placement across Vulkan RenderPass, Vulkan DynamicRendering, and DX12 (including DX12 resolve tasks).
- **`FrameTransientPool` hygiene**: Switch `MakeRoom` eviction from FIFO-first-expired to LRU, purge stale-epoch entries proactively, guard zero divisors in image byte estimation, account for `extent.depth` and block-compressed extents, and deduplicate shader/sampler retention pointers per compile.

### 4. Structural Simplification & Dead-Code Retirement

- **Decouple `DirectFrameContext`**: Extract `DirectFrameContext` into a standalone thin class (~60 LOC, fence ring + `WaitIdle()` in destructor, fixing Metal's missing `WaitIdle()`), removing `DirectFrameContext` inheritance from `BackendFrameContext` and eliminating dead descriptor/compiler/worker pools in direct mode and the unused `slot.pool` in DX12 explicit mode.
- **Retire zero-production-caller legacy wrappers**:
  - Remove `ClientViewport.{h,cpp}`, `RenderViewport.{h,cpp}`, `DeviceFrameDispatcher.h` (tests use `sky::TaskDispatcher` directly), `RasterShaderResolver.{h,cpp}` (moving test-only `ResolveRasterShader` into `GpuTestSupport.h`), unused `PassResourceBindings::Apply(RasterDraw&, span)`, and unused `PreparedRasterView::pins`.
  - Replace pure virtual `Fullscreen(FrameRasterPass)` on `FrameGraphDeclarations`/`FrameComposer`/`SceneExtensionContext` with non-virtual `FrameGraphDeclarations::Fullscreen` + `ValidateFullscreenPass`/`SubmitFullscreen` forwarding to `Raster()` (with `FrameGraphBuilder::Fullscreen` delegating to `ValidateFullscreenPass`).
- **Keep Vulkan's two compilers independent while sharing non-raster helpers**: Per `aurora-framegraph` main spec, preserve separate `VulkanRenderPassCompiler` and `VulkanDynamicRenderingCompiler` + distinct encoders, while moving identical copy/image-copy/compute/custom lowering (`LowerVulkanNonRasterPass`), draw chunking (`AppendVulkanDrawChunks`), and `Finish()` helpers into `VulkanGraphResources.{h,cpp}`.
- **Deduplicate binding materialization & forwarding shells**: Return the validated `FrameBindingGroupUse` from `FrameGraphServices::ValidateParameterResources` so `FrameComposer::MaterializeParameters` eliminates duplicate `SetRasterBindings` work; add `ForwardingFrameGraphBuildContext` in `IRenderFeature.h` to simplify `SceneExtensionContext`.

## Risks / Trade-offs

- **Retiring `ClientViewport` / `RenderViewport` / `DeviceFrameDispatcher`**: Explicitly breaks 3 legacy unit tests (`ClientViewportTest`, `DeviceFrameDispatcherTest`, `DeviceFrameDispatcherBenchmark`) that have zero production callers. Mitigation: migrate `DeviceFrameDispatcher*` tests to `sky::TaskDispatcher` directly, keep `DirectFrameContext` smoke tests on the new standalone `DirectFrameContext`, and remove `ClientViewportTest`'s obsolete viewport test alongside the removed spec requirements.
- **Transient `Finish()` elision**: Requires accurate per-entry last-state tracking in `FrameTransientPool` so a transient image reused across frames transitions from its actual retained native layout rather than assuming `UNDEFINED`/`GENERAL`. Mitigation: add explicit cross-frame transient reuse native tests on Vulkan dynamic, Vulkan render-pass, and DX12 with validation enabled.
- **Lock-free PSO compilation in `FrameObjectCache`**: Two threads compiling the exact same unseen pipeline simultaneously could do redundant work under optimistic insert. Mitigation: use lightweight per-key condition/in-flight slot or accept rare cold-start duplicate compile before deduplicating on insert (far better than blocking all threads on a global mutex).

## Verification Plan

- Build all affected static libraries, RHI backend DLLs (`Aurora.Vulkan`, `Aurora.DX12`), `Aurora.Render`, `SandboxModule`, and test targets on Windows (VS 2022 Debug).
- Add targeted unit + native regression tests covering every Critical/High fix:
  - DX12 `RGBA16_SFLOAT` MSAA color resolve, aliased transient same-state barrier, `LoadOp::DONT_CARE` + partial copy, and `ImageLayout::GENERAL` storage image.
  - Vulkan + DX12 transient reuse across frames with zero validation errors and no end-of-frame `GENERAL` decompression barrier.
  - Imported buffer size mismatch & imported image descriptor/format-vs-usage rejection; `ComputeIndirectDispatch` preserving upstream clear; `INDIRECT` + `STORAGE` allowed while intra-pass `STORAGE` read/write hazard rejected; `BGRA8` copy; `RGBA8+LINEAR` + `R32F+NEAREST` same-stage sampling.
  - Same-lease retry after `Cancel`/failure (bounded command-list count, zero descriptor/scratch leak, `DEVICE_LOST` error propagation), DX12 parallel raster + compute frame.
  - Multi-submesh TSAA `overlay.depth`, native sampler reuse across draws, `FrameFeatureRegistry` tombstone reuse past 1024 registrations, and `FrameObjectCache` concurrent lookup + `VulkanRenderPassCache` eviction without PSO orphaning.
- Run full `Aurora.RHITest`, `Aurora.CoreTest`, `Aurora.PipelineTest`, `Aurora.Renderer.ResourceTest`, `Aurora.Renderer.GpuSubmissionTest` (including TSAA Quality/Resolve/Runtime/Borrower tests), `Weather.NativeTest`, `CMakeSourceOwnership`, `shader_headers --check`, `openspec validate --strict`, and `git diff --check`.
