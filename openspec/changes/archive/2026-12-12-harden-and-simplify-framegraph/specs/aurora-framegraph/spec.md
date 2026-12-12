## MODIFIED Requirements

### Requirement: Resource declaration: Import vs Create

FrameGraph SHALL validate both imported and transient resource declarations consistently before pass lowering. Imported buffers SHALL match `buffer->GetSize()`, and imported images SHALL match `image->GetDescriptor()` in extent, format, mip levels, array layers, sample count, and usage flags. Format-vs-usage legality, cube-map invariants, and array-layer limits SHALL apply equally to imported and transient images. `BGRA8_UNORM` and `BGRA8_SRGB` SHALL be accepted wherever 8-bit 4-channel color copy or view operations are supported. Enum bounds on graph buffer states, copy directions, resolve modes, resource use kinds, and frame buffer kinds SHALL use exclusive `END` sentinels without holes.

#### Scenario: Imported image descriptor mismatch or illegal usage
- **WHEN** a graph imports an image whose declared descriptor differs from `image->GetDescriptor()` or binds an imported `D32` image as a storage or color target
- **THEN** `AnalyzeFrameGraph` rejects the graph explicitly before native compilation without invoking backend calls

#### Scenario: Imported buffer size mismatch
- **WHEN** a graph imports a buffer with a declared size different from `buffer->GetSize()`
- **THEN** `AnalyzeFrameGraph` rejects the graph explicitly regardless of whether the graph was constructed through `FrameGraphBuilder`

#### Scenario: Swapchain BGRA8 image copy
- **WHEN** a graph executes a `BufferImageCopyPass` targeting a valid `BGRA8_UNORM` or `BGRA8_SRGB` image with matching `TRANSFER_DST` usage
- **THEN** analysis and all native backends accept and execute the copy consistently

### Requirement: Compile 推导 barrier 并自动 emit

Compile SHALL derive exact native barriers and layouts without emitting illegal duplicate subresource transitions in a single D3D12 `ResourceBarrier()` call. On DX12, `ImageLayout::GENERAL` SHALL remain mapped to `D3D12_RESOURCE_STATE_COMMON` as the universal neutral inter-frame layout (supporting non-UAV offscreen targets while intra-pass `STORAGE` uses transition to `D3D12_RESOURCE_STATE_UNORDERED_ACCESS`), and `LoadOp::DONT_CARE` on an uninitialized target SHALL initialize native metadata before rendering so subsequent partial writes do not discard rendered pixels. Multi-subresource `ImageWriteBarrier` SHALL track initialization and state across every subresource in the declared range. End-of-frame `Finish()` transitions SHALL NOT force discarded transient resources into `GENERAL` or `COMMON`; instead, `FrameTransientPool` SHALL retain each pooled backing's last GPU layout/state for subsequent frame transitions.

#### Scenario: Aliased transient same-state reuse on DX12
- **WHEN** two non-overlapping transient render targets share a physical backing and both execute in `D3D12_RESOURCE_STATE_RENDER_TARGET`
- **THEN** DX12 emits valid barrier batches with no duplicate subresource transitions in a single `ResourceBarrier()` call and zero debug-layer errors

#### Scenario: DONT_CARE raster followed by partial copy on DX12
- **WHEN** a raster pass writes an uninitialized target with `LoadOp::DONT_CARE` and a subsequent pass uploads a partial rectangle via `BufferImageCopyPass`
- **THEN** the partial copy preserves the pixels rendered by the first pass instead of issuing `DiscardResource` over them

#### Scenario: Transient resource end-of-frame elision and cross-frame reuse
- **WHEN** a transient render target or depth buffer completes its last pass and is later reused from `FrameTransientPool`
- **THEN** the producing frame omits unnecessary end-of-frame `GENERAL`/`COMMON` transitions, and the reusing frame transitions accurately from the backing's retained native state with zero validation errors

### Requirement: Pass culling 自动剔除未消费 pass

Backward dead-pass culling SHALL preserve any pass whose outputs may still be visible after a sparse or conditionally zero-sized write. In particular, `ComputeIndirectDispatch` SHALL NOT unconditionally mark its declared write range as fully overwritten for culling purposes, so upstream clear or initialization passes remain live when an indirect dispatch may execute zero workgroups.

#### Scenario: Indirect compute dispatch after clear
- **WHEN** a pass clears or initializes a buffer or image and a downstream `FrameComputePass` uses `ComputeIndirectDispatch` writing to that resource
- **THEN** culling retains the upstream initialization pass even if the compute pass declares `WRITE` over the full range

### Requirement: Transient pool 复用底层 RHI 资源

`FrameTransientPool` SHALL evict expired entries in least-recently-used order, purge stale-epoch entries without starving active allocations, guard zero divisors and account for 3D depth and block-compressed footprints when estimating logical image bytes, retain each pooled backing's last native layout/state, and deduplicate per-compile retained shader/sampler references.

#### Scenario: LRU eviction and stale-epoch cleanup
- **WHEN** the transient pool reaches its object or byte limit after an epoch change or mixed hot/cold resource usage
- **THEN** stale-epoch entries are purged first and eviction removes the least-recently-used expired entry rather than hot per-frame targets

### Requirement: Compute/Custom pass 的声明访问

`ValidatePassKinds` SHALL allow a single buffer to serve disjoint `INDIRECT` and read-only `STORAGE`/`UNIFORM` (or disjoint `UNIFORM` and read-only `STORAGE`) bindings within a pass, reject writable `STORAGE` combined with another buffer state on the same buffer, and reject conflicting overlapping writable `STORAGE` accesses (`READ`+`WRITE`, `WRITE`+`WRITE`, or conflicting `READ_ONLY`/`READ_WRITE`) within the same Compute or Raster pass before backend compilation (while `FrameCustomPass` allows repeated declarations for callback-managed synchronization). `ValidateFrameFormatFeatures` SHALL guard null/out-of-bounds references, cover `FrameCustomPass` and `D32` (keeping `RGBA16_SFLOAT` exempt per mandatory 16-bit float filtering), and SHALL NOT falsely reject a shader stage that samples a filterable format with a `LINEAR` sampler alongside an unfilterable format with a `NEAREST` sampler.

#### Scenario: Indirect compute reading the same buffer as indirect and read-only storage
- **WHEN** a `FrameComputePass` uses `ComputeIndirectDispatch` and also binds disjoint ranges of the same buffer as read-only `STORAGE` or `UNIFORM`
- **THEN** graph analysis accepts the pass instead of emitting a uniform-vs-storage conflict error

#### Scenario: Intra-pass storage read/write hazard
- **WHEN** a Compute or Raster pass binds overlapping ranges of the same writable storage buffer or storage image subresource as both `READ` and `WRITE` (or conflicting `WRITE`+`WRITE`)
- **THEN** graph analysis rejects the pass explicitly across all backends instead of allowing a silent race on Vulkan or a late compile failure on DX12

### Requirement: 后端完整编译与 native pass 构建

All backends SHALL honor the actual color attachment format during MSAA color resolve (including `RGBA16_SFLOAT`, `RGBA8_SRGB`, `BGRA8_UNORM`, and `R32_SFLOAT` on DX12), normalize zero-extent draw scissors identically to `{{0, 0}, extent}` (resetting non-zero offsets on Vulkan), and enforce uniform raster `STORAGE_BUFFER_DYNAMIC` support/rejection without silent omission on Metal. Backend object caches (`FrameObjectCache`) SHALL use hash-indexed LRU storage (capacity at least 2048) and compile PSOs/render passes outside the global map lock; `VulkanRenderPassCache` SHALL derive pipeline-key identity from canonical render-pass content rather than a monotonic counter so eviction never orphans PSOs. Immutable device capabilities and per-slot GPU profiling query pools/heaps SHALL be cached rather than recreated every frame, and Vulkan query readback SHALL wait (`VK_QUERY_RESULT_WAIT_BIT`) after fence completion.

#### Scenario: DX12 HDR MSAA color resolve
- **WHEN** a DX12 raster pass resolves an `RGBA16_SFLOAT` or `RGBA8_SRGB` MSAA color attachment
- **THEN** `ResolveSubresource` uses the actual attachment `DXGI_FORMAT` and produces bit-accurate output with zero debug-layer errors

#### Scenario: RenderPass cache eviction does not orphan PSOs
- **WHEN** `VulkanRenderPassCache` evicts an entry and later recreates an identical render pass
- **THEN** the canonical identity matches the prior entry and `FrameObjectCache` reuses the existing PSO without recompilation

### Requirement: 后端编译计划身份与单次消费

Vulkan and DX12 SHALL share an atomic work-pulling async encoding dispatcher in `rhi/common` (`FrameEncodingDispatcher`) dispatching at most `min(itemCount, workerCount)` worker jobs via bounded-wakeup `ThreadPool::ScheduleBatch`, with consistent `slot.issued`, retry, `Cancel`, `DEVICE_LOST`, and event-driven completion wakeup (`DeviceFrameContext::SetEncodingWakeup` -> `CpuRenderCoordinator`) semantics. Both backends SHALL take an inline serial fast path when planned parallel work is `<= 1` batch/task and SHALL scale draw chunking and DX12 contiguous command-list batching adaptively within `maxRecordingsPerSlot` so enabling `parallelNum > 1` never fails large scenes that succeed serially. DX12 worker partitions SHALL share one `ID3D12CommandAllocator` per `(slot, worker)` (with dedicated per-slot coordinator serial partitions) and run `const noexcept` parallel encoding without shared mutable error state; Vulkan worker secondary pools SHALL use `VK_COMMAND_POOL_CREATE_TRANSIENT_BIT` without `RESET_COMMAND_BUFFER_BIT` and SHALL execute small (`< 32`-draw) passes inline alongside secondary-CB heavy passes. Re-dispatching or re-compiling on the same `(slot, generation)` after cancellation or discard SHALL reset worker command pools via a monotonic encoding session ID and roll back uncommitted descriptor and scratch allocations. `Cancel()` SHALL validate lease ownership and terminal state. `Submit()` SHALL report `FrameErrorCode::DEVICE_LOST` (not `SUBMIT_REJECTED`) when the queue rejects with `GpuErrorCode::DEVICE_LOST`. DX12 frames containing `FrameComputePass` SHALL continue to allow parallel worker encoding while keeping `FrameCustomPass` on the coordinator path.

#### Scenario: Same-lease cancel and retry bounds worker command pools
- **WHEN** a frame plan is compiled, dispatched, cancelled, collected, and re-compiled on the same `(slot, generation)` repeatedly
- **THEN** worker command pools reset per encoding session, uncommitted descriptors and scratch bytes are reclaimed, and command-list and allocator counts stay bounded

#### Scenario: Large draw scene adapts within recording budget under parallel workers
- **WHEN** a scene whose draw count exceeds `maxRecordingsPerSlot * 32` is compiled and dispatched with `parallelNum > 1` on Vulkan or DX12
- **THEN** Vulkan scales secondary chunks (keeping small passes inline) and DX12 coalesces tasks into `<= min(maxRecordingsPerSlot, parallelNum * 2)` coarse batches using at most one `ID3D12CommandAllocator` per `(slot, worker)`, succeeding with bit-exact output

#### Scenario: Async encoding completion wakes coordinator without poll delay
- **WHEN** `RendererRuntime` runs with `encodeWorkers > 1` and a parallel encoding batch finishes on worker threads
- **THEN** the completion wakeup immediately unblocks `CpuRenderCoordinator` to collect and submit the finished frame ahead of preparing subsequent queued packets

#### Scenario: Device lost propagates exact error code on Submit
- **WHEN** `Queue::TrySubmit` fails with `GpuErrorCode::DEVICE_LOST`
- **THEN** `DeviceFrameContext::Submit` transitions to terminal state and returns `FrameErrorCode::DEVICE_LOST`

### Requirement: Vulkan 独立 compiler 与对应 encoder

Vulkan SHALL continue to provide separate RenderPass and Dynamic Rendering compilers and encoders whose mode is fixed at `DeviceFrameContext` creation, while sharing internal non-raster pass lowering (`Copy`, `ImageCopy`, `Compute`, `Custom`), draw chunking, and `Finish()` helpers to eliminate duplication and behavioral drift.

#### Scenario: Identical non-raster behavior across Vulkan modes
- **WHEN** the same copy, compute, custom, and chunked raster graph compiles under Vulkan RenderPass and Vulkan Dynamic Rendering
- **THEN** both modes execute shared non-raster lowering and chunking while generating their distinct native render-pass and dynamic-rendering scopes

## ADDED Requirements

### Requirement: Standalone DirectFrameContext isolation

`DirectFrameContext` compatibility hosting SHALL be implemented as a standalone lightweight class independent of `BackendFrameContext`, owning only its direct fence ring and draining its queue (`WaitIdle()`) on destruction across Vulkan, DX12, and Metal, without allocating explicit-RDG descriptor pools, frame compilers, or worker thread pools.

#### Scenario: Metal DirectFrameContext safe destruction
- **WHEN** a Metal `DirectFrameContext` with submitted direct work is destroyed
- **THEN** its destructor drains the queue before releasing fences or pools and never allocates unused RDG compiler or worker pools
