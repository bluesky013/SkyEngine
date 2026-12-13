# Tasks: Harden and Simplify Aurora FrameGraph (Change 1)

## 1. Backend Correctness & Parity (Vulkan / DX12 / Metal)

- [x] 1.1 Fix DX12 MSAA color resolve (`D3D12ColorResolveStep` carries actual `DXGI_FORMAT`), split aliased transient same-state transitions into legal barrier batches, and fix `LoadOp::DONT_CARE` + multi-subresource `ImageWriteBarrier` tracking.
- [x] 1.2 Keep `ImageLayout::GENERAL` mapped to `D3D12_RESOURCE_STATE_COMMON` as the universal neutral inter-frame layout (while intra-pass `STORAGE` uses `UNORDERED_ACCESS`), elide end-of-frame `Finish()` transitions on transient images/buffers in Vulkan and DX12, and retain each pooled transient backing's last native layout/state in `FrameTransientPool` committed only on `SubmissionAccepted`.
- [x] 1.3 Unify zero-extent scissor normalization (fixing Vulkan non-zero offset bug), align raster `STORAGE_BUFFER_DYNAMIC` handling across all 3 backends (removing silent omission on Metal), fix missing null checks on samplers, and fix Vulkan `VK_QUERY_RESULT_WAIT_BIT` + aligned GPU profile timestamp scopes.

## 2. RDG Analysis & Core Graph Soundness

- [x] 2.1 Validate imported buffer sizes and imported image descriptors/format-vs-usage parity in `FrameGraphAnalysis`, check buffer/image usage flags in copy/draw passes, and allow `BGRA8_UNORM`/`BGRA8_SRGB` in `BufferImageCopyPass`, `ResolveInitializedImageContents`, and `ResolveRasterImageView`.
- [x] 2.2 Fix `ValidatePassKinds` (allow disjoint `INDIRECT` + `STORAGE`/`UNIFORM`, detect intra-pass `STORAGE` read/write hazards), prevent `ComputeIndirectDispatch` from unconditionally culling upstream writes, and harden `ValidateFrameFormatFeatures` (null/bounds guards, Custom pass coverage, no cross-stage sampler false rejection).
- [x] 2.3 Add exclusive `END` enum sentinels (`CopyBufferState`, `ImageCopyDirection`, `DepthResolveMode`, `FrameBufferKind` closing hole `2`, `FrameBufferUseKind`, `FrameImageUseKind`), replace throwing `FrameFeatureRegistry` `.at()` and unchecked `PreparedRaster` `std::get`, reclaim retired `FrameFeatureRegistry` tombstones, fix `PassResourceBindings` `declaredBlocks` lookup, and preserve `SKY_ENABLE_RESOURCE_NAME` debug names.
- [x] 2.4 Add native `Sampler` deduplication cache in `FrameComposer`, and fix `SceneRenderFeature` multi-submesh `scene.tsaa.overlay.depth` matching.

## 3. Unified Async Encoding & Lease Retry FSM

- [x] 3.1 Add `ThreadPool::ScheduleBatch` bounded-wakeup batch enqueue (also used by `TaskDispatcher::Submit`), replace `TaskDispatcher`/`std::future` in `FrameEncodingDispatcher` with atomic work-pulling (`<= workerCount` jobs + monotonic `encodingSessionId`), and wire `DeviceFrameContext::SetEncodingWakeup` -> `FramePacketQueue::Wake()` into `CpuRenderCoordinator`/`RendererRuntime`.
- [x] 3.2 Refactor DX12 worker partitions to 1 shared `ID3D12CommandAllocator` per `(slot, worker)` + dedicated coordinator serial partition, cost-weighted coarse contiguous batching (`<= min(maxRecordings, workers * 2)`), `const noexcept` `EncodeParallelBatch` / `EncodeSerial` (deleting mutable `encodeError`), and per-command-list state tracking; upgrade Vulkan to adaptive `PlanVulkanDrawChunks` with mixed inline/secondary execution, `VK_COMMAND_POOL_CREATE_TRANSIENT_BIT` worker pools, pipeline dedup, `<= 1` inline fast paths, and post-barrier GPU timestamp alignment.
- [x] 3.3 Move `Compile()` transaction lifecycle and rollback into `BackendFrameContext::Compile()`, unify `slot.issued` across serial/parallel paths, validate `Cancel()`, propagate `FrameErrorCode::DEVICE_LOST` from `Submit()`, and allow DX12 parallel encoding in frames containing `FrameComputePass` (keeping `FrameCustomPass` coordinator-only).

## 4. Cache & Per-Frame Allocation Hygiene

- [x] 4.1 Upgrade `FrameObjectCache` to hash-indexed LRU (capacity >= 2048) with pre-hashed compact keys and lock-free compilation outside the map mutex; key `VulkanRenderPassCache` by canonical content hash instead of `nextIdentity++`.
- [x] 4.2 Move `VkQueryPool` / `ID3D12QueryHeap` + readback buffer into per-slot persistent storage, cache immutable device capabilities on `Device::Init`, batch `vkUpdateDescriptorSets` per set, and fix `FrameTransientPool` LRU eviction, stale-epoch cleanup, byte-budget guards, and shader/sampler retention dedup.

## 5. Structural Simplification & Dead-Code Retirement

- [x] 5.1 Decouple `DirectFrameContext` into a standalone thin class with `WaitIdle()` in destructor (fixing Metal leak and removing dead RDG pools in direct mode and unused `slot.pool` in DX12 explicit mode).
- [x] 5.2 Retire zero-production-caller `ClientViewport`, `RenderViewport`, `DeviceFrameDispatcher.h`, `RasterShaderResolver`, unused `PassResourceBindings::Apply(RasterDraw&, span)`, unused `PreparedRasterView::pins`, and virtual `Fullscreen()` plumbing (replaced with a free helper).
- [x] 5.3 Share internal non-raster lowering, draw chunking, and `Finish()` helpers between `VulkanRenderPassCompiler` and `VulkanDynamicRenderingCompiler` (preserving independent compilers/encoders), consolidate `MaterializeParameters` duplicate validation, and reduce `SceneExtensionContext` forwarding boilerplate.

## 6. Build & Verification

- [x] 6.1 Add unit and native GPU regression tests for all Critical/High fixes and Plan B parallel upgrades (DX12 HDR MSAA resolve, aliased barriers, `DONT_CARE` partial copy, transient cross-frame reuse, imported descriptor/size checks, indirect compute culling, intra-pass storage hazards, `BGRA8` copy, same-lease cancel/retry, DX12 compute+parallel raster, `ThreadPool::ScheduleBatch`, `FramePacketQueue::Wake`, DX12 shared allocator + coarse batching + inline fast path + wakeup, Vulkan adaptive chunking + transient worker pools + inline fast path + wakeup, sampler cache, multi-submesh overlay depth, registry tombstone eviction, cache eviction without PSO orphaning).
- [x] 6.2 Build all affected Core/Aurora/Weather/Particle/Sandbox libraries, modules, and tests on Windows (VS 2022 Debug), run `CMakeSourceOwnership`, `shader_headers --check`, `openspec validate --strict`, and `git diff --check`.
- [x] 6.3 Execute full `CoreTest` (async), `Aurora.RHITest`, `Aurora.CoreTest`, `Aurora.PipelineTest`, `Aurora.Renderer.CoordinatorTest`, `Aurora.Renderer.ChunkPrepareTest`, `Aurora.Renderer.ParallelPrepareTest`, `Aurora.Renderer.ResourceTest`, `Aurora.Renderer.GpuSubmissionTest` (incl. TSAA Quality/Resolve/Runtime), `Particle.RenderTest`, and `Weather.NativeTest` across Vulkan dynamic, Vulkan render-pass, and DX12 with validation enabled.
