# Design: Upgrade FrameGraph Heap Aliasing, Production Multi-Worker Execution, and Telemetry (Change 3A)

## Context

Change 2 (`39180c22`) landed shared linear uploads, MRT, read-only depth, `ClearImagePass`, per-draw CPU hot-path optimization, and lifetime-safe Vulkan `VkImageView`/`VkFramebuffer` caches. Codebase audits identified three concrete gaps for Change 3A:

1. **Memory**: `FrameTransientPool` (`engine/aurora/rhi/common/FrameTransientPool.cpp`) only aliases identical descriptors (`IsSameImageStorage` / matching buffer size+usage). Non-overlapping transient targets of differing formats or dimensions (e.g., shadow maps, HDR color, TSAA motion, GI probes, downsampled targets) allocate separate GPU memory blocks.
2. **Parallelism**: `RendererInitInfo` defaults `prepareWorkers = 1, encodeWorkers = 1`, neither `AuroraModule` nor `EditorRenderer` overrides them, `RendererRuntime.cpp` hardcodes `rowsPerChunk = 1024` and sleeps 1ms under backpressure, `PrepareOutputConfig` reserves worst-case `5 * rowsPerChunk` against `65536` records, DX12 sets `plan->coordinatorOnly` on any `FrameCustomPass`, and Vulkan's `PlanVulkanDrawChunks` ignores frames with multiple moderate (`< 32` draws) raster passes.
3. **Observability**: `FrameComputePass`/`FrameCustomPass`/`BufferImageCopyPass` lack `profileLabel` and GPU timestamps, `VulkanProfile::Read` issues N+1 blocking `vkGetQueryPoolResults` calls, GPU profiling cannot be toggled at runtime, cache/pool stats (`FrameTransientPool`, `VulkanFramebufferCache`, `FrameObjectCache`) are not surfaced, `EditorShell::SetFrameStats` is never called, and `ViewportOverlayFlagBit::PROFILER` is unwired.

## Goals / Non-Goals

- **Goals**:
  1. Implement true cross-descriptor physical transient heap aliasing on Vulkan (`VMA 3.2.1`), DX12 (`D3D12MA 3.1.0` Tier 1 & Tier 2), and Metal (`MTLHeapTypePlacement`) with zero steady-state view/framebuffer churn and full in-flight/parallel safety.
  2. Enable safe, bounded multi-worker preparation and encoding by default in production (`AuroraModule` / `EditorRenderer`) with CLI overrides, adaptive prepare chunking, wakeup-driven backpressure, DX12 custom-pass boundary batching, Vulkan multi-pass parallel distribution, and stress verification.
  3. Surface structured FrameGraph CPU/GPU/memory/parallelism/cache telemetry with runtime GPU profiling toggling and wire it into the editor status bar, viewport profiler HUD, and docked FrameGraph Profiler panel.
- **Non-Goals**:
  - Async Compute / Transfer multi-queue scheduling and Vulkan QFOT (Change 3B).
  - `RasterDraw` fixed-state expansion (`cullMode`/`depthBias`/`polygonMode`/`topology`/`viewport`), `CopyImagePass`/`BlitImagePass`, or Stencil attachments (Change 2.5).
  - Unifying `Raster*Binding` vs `Frame*Binding` or refactoring `IRenderFeature.h`.

## Decisions

### 1. Two-Layer Cross-Descriptor Transient Heap Aliasing

- **Dual Aliasing Modes (`TransientAliasingMode` in `Device.h`)**:
  - Add `enum class TransientAliasingMode : uint8_t { OBJECT = 0, HEAP, END };` exposed on `DeviceInit`, `FrameTransientPoolLimits`, `RendererInitInfo`, and `RendererInfo`, with CLI flag `--aurora-transient-aliasing object|heap` and runtime switching via `FrameTransientPool::SetAliasingMode` / `IRenderer::SetTransientAliasingMode` (taking effect on the next frame while in-flight `transientLease`s keep active blocks/entries alive safely).
  - **`OBJECT` mode**: runs only Layer 1 (`AssignBacking` same-descriptor object reuse) and standalone pooled entries—zero `CreateTransientHeap` calls and zero cross-descriptor aliasing barriers.
  - **`HEAP` mode (default)**: preserves Layer 1 same-descriptor reuse (sharing the same placed handle at identical offsets with zero extra `VkImage`/`VkImageView`/`VkFramebuffer`) and layers deterministic cross-descriptor physical heap aliasing (Layer 2) beneath it; falls back cleanly to `OBJECT` if the backend lacks placement support.
- **4 Disjoint Heap Classes (`TransientHeapClass` in `rhi/interface/include/aurora/rhi/Device.h`)**:
  - `BUFFER`: `GPU_ONLY` transient buffers.
  - `TEXTURE_NON_RT`: `GPU_ONLY` X1 images without `RENDER_TARGET` / `DEPTH_STENCIL`.
  - `TEXTURE_RT_DS`: `GPU_ONLY` X1 `RENDER_TARGET` or `DEPTH_STENCIL` images (where most transient VRAM resides).
  - `TEXTURE_MSAA`: `GPU_ONLY` multisampled (`samples > X1`) images (4 MiB alignment on DX12 without bloating non-MSAA heaps).
  - Separating buffers from optimal images eliminates Vulkan `bufferImageGranularity` hazards inside a single `VmaAllocation` and directly satisfies DX12 `D3D12_RESOURCE_HEAP_TIER_1` (`ALLOW_ONLY_BUFFERS` / `ALLOW_ONLY_NON_RT_DS_TEXTURES` / `ALLOW_ONLY_RT_DS_TEXTURES`) as well as Tier 2.
- **RHI Interface Hooks (`Device.h`)**:
  - Add `enum class TransientHeapClass : uint8_t { BUFFER, TEXTURE_NON_RT, TEXTURE_RT_DS, TEXTURE_MSAA, END };`
  - Add `struct TransientMemoryRequirements { uint64_t size = 0; uint64_t alignment = 0; uint32_t memoryTypeBits = 0; bool valid = false; };`
  - Add `class TransientMemoryHeap : public RefObject` exposing `GetHeapClass()`, `GetSize()`, `GetAlignment()`, `GetMemoryTypeBits()`.
  - Add virtual hooks on `Device` (with safe default no-ops so mock test devices require no boilerplate):
    - `GetTransientBufferMemoryRequirements(const Buffer::Descriptor &)`
    - `GetTransientImageMemoryRequirements(const Image::Descriptor &)`
    - `CreateTransientHeap(TransientHeapClass, uint64_t size, uint64_t alignment, uint32_t memoryTypeBits)`
    - `CreateAliasingBuffer(TransientMemoryHeap &, uint64_t offset, const Buffer::Descriptor &)`
    - `CreateAliasingImage(TransientMemoryHeap &, uint64_t offset, const Image::Descriptor &)`
- **Offline 2D Strip-Packing Planner (`engine/aurora/rhi/common/TransientHeapPlanner.{h,cpp}`)**:
  - Pure, RHI-independent **Size-Descending + Best-Fit Gap** 2D lifetime-offset strip packer taking `TransientAllocationItem { resourceIndex, isImage, heapClass, memoryTypeBits, size, alignment, firstPass, lastPass }`.
  - **Activation rule (zero regression on tiny/non-aliasing graphs)**: Active only when `mode == TransientAliasingMode::HEAP` and the backend supports placement heaps. Within each `(heapClass, compatible memoryTypeBits)` partition, allocate via shared `TransientHeapBlock` when at least 2 roots have non-overlapping lifetimes `[first, last]` (so aliasing actually saves memory) OR when an idle compatible `TransientHeapBlock` already exists and fits within `limits.bytes`. Graphs with zero aliasing opportunity or tiny sub-64 KiB unit-test budgets continue using standalone pooled entries seamlessly.
  - **Packing algorithm**:
    1. Sort candidate items deterministically by `size DESC`, then lifetime span `(lastPass - firstPass) DESC`, then `firstPass ASC`, then stable `resourceIndex ASC`.
    2. For each item, collect occupied byte intervals `[other.offset, other.end)` of already-placed items in the same block whose `[firstPass, lastPass]` overlaps `[item.firstPass, item.lastPass]`, sort and merge overlapping intervals, and derive the ordered list of free gaps below the current block high-water mark.
    3. Pick the **Best-Fit Gap** where `alignUp(gap.start, item.alignment) + item.size <= gap.end` that minimizes leftover waste `(gap.end - (alignedStart + item.size))` (tie-break: lowest aligned offset); if no gap fits, append at `alignUp(highWater, item.alignment)` (opening a new block if exceeding single-block budget).
    4. Record minimal covering `HeapAliasDependency { uint32_t heapIndex; bool prevIsImage; uint32_t prevResource; bool nextIsImage; uint32_t nextResource; }` pairs for earlier-lifetime items (`prev.lastPass < item.firstPass`) whose byte ranges overlap `[item.offset, item.end)`.
  - Heap sizing: round new block sizes up to deterministic buckets (`max(alignment, 256 KiB)` for small heaps, `1 MiB` multiples above `1 MiB`, `4 MiB` multiples for `TEXTURE_MSAA`) so steady-state frames reuse identical blocks without thrashing.
- **Placed Resource Cache Inside `TransientHeapBlock` (Zero Steady-State Churn)**:
  - Each pooled `TransientHeapBlock` owns `CounterPtr<TransientMemoryHeap> heap`, `epoch`, `lastUsedTick`, `std::weak_ptr<const void> borrower` (pinned by `FrameResourceBindings::transientLease`), and a bounded placed-resource cache (e.g., max 64 images + 64 buffers per block) keyed by `(offset, descriptor)`.
  - For DX12, each cached placed `Image` also stores its own `std::shared_ptr<std::vector<uint32_t>> nativeStates` plus the block tracks `lastActiveResource` so cross-frame aliasing emits a valid `D3D12_RESOURCE_BARRIER_TYPE_ALIASING` on first use.
  - Reusing the exact placed `VulkanImage` across frames preserves `VulkanImage::mId`, achieving 100% steady-state hits in `VulkanImage` view cache and `VulkanFramebufferCache` with zero per-frame `vkCreateImage`/`vkCreateImageView`/`vkCreateFramebuffer` calls.
  - On block eviction or pool teardown, cached `ImagePtr`/`BufferPtr` entries are cleared *before* releasing `heap`, synchronously triggering `~VulkanImage()` -> `InvalidateImage(mId)` -> destroy views -> `vmaDestroyImage(alloc, img, VK_NULL_HANDLE)` -> `vmaFreeMemory`, and on DX12 `resource.Reset()` -> `allocation.Reset()`.
  - Because each block's `borrower` is pinned by `transientLease`, concurrently in-flight frames (`inflightNum >= 2`) never share an active `TransientHeapBlock`; each in-flight slot borrows an idle block and returns it upon GPU fence retirement.
- **Backend Synchronization & Correctness Details**:
  - **Vulkan**:
    - Load `vkCreateImage`, `vkCreateBuffer`, `vkDestroyBuffer`, `vkGetImageMemoryRequirements`, `vkGetBufferMemoryRequirements` (plus optional `vkGetDeviceImageMemoryRequirements`/`vkGetDeviceBufferMemoryRequirements` on 1.3) in `VulkanFunctions`.
    - Allocate `VulkanTransientHeap` via `vmaAllocateMemory` with `VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT` and exact `alignment`/`memoryTypeBits`; create placed images with `VK_IMAGE_CREATE_ALIAS_BIT` + `vmaCreateAliasingImage2`, and placed buffers with `vmaCreateAliasingBuffer2`; fix `~VulkanBuffer()` to call `vmaDestroyBuffer(allocator, buffer, VK_NULL_HANDLE)` when `owned && allocation == VK_NULL_HANDLE`.
    - Add `std::vector<VkMemoryBarrier2> memory` to `VulkanBarriers` and wire it into `VkDependencyInfo`. Track per-heap active stages/accesses in `VulkanGraphResources`; when a pass activates a placed resource `B` aliasing prior owner `A` (including read-only WAR hazards where `A` was last read in a shader!), emit a `VkMemoryBarrier2` covering `A`'s last stage/access -> `B`'s first stage/access before `B`'s `UNDEFINED -> target` transition. Add `before` barriers to `RenderPassClearStep` in `VulkanRenderPassCompiler.cpp`.
  - **DX12**:
    - Query `allocator->GetD3D12Options().ResourceHeapTier` (`TIER_1` vs `TIER_2`); pass matching `ExtraHeapFlags` (`ALLOW_ONLY_BUFFERS` / `ALLOW_ONLY_NON_RT_DS_TEXTURES` / `ALLOW_ONLY_RT_DS_TEXTURES` on Tier 1, `ALLOW_ALL_BUFFERS_AND_TEXTURES` on Tier 2) to `allocator->AllocateMemory` with `ALLOCATION_FLAG_COMMITTED` for exact offset-0 alignment (64 KiB / 4 MiB for MSAA).
    - Create placed resources via `allocator->CreateAliasingResource(..., D3D12_RESOURCE_STATE_COMMON, nullptr, ...)` (`nullptr` optimized clear value avoids `MISMATCHINGCLEARVALUE` warnings when reused across varying clears).
    - Emit real `D3D12_RESOURCE_BARRIER_TYPE_ALIASING` (`{pResourceBefore = prevOrNull, pResourceAfter = next}`) into `task.beforeAliasing` before `task.before` / `task.initializeImages` whenever activating an aliased placed resource; force `imageReady[B]` to `false` on aliasing activation, and extend `PrepareInputs()` so first-use UAV (`STORAGE`) writes on uninitialized RT/DS placed resources execute `DiscardResource` before `UNORDERED_ACCESS`.
  - **Metal**:
    - Allocate `MTLHeapDescriptor` with `MTLHeapTypePlacement`, `MTLStorageModePrivate`, `MTLHazardTrackingModeUntracked` (macOS 10.15+ / iOS 13+); place via `newTextureWithDescriptor:offset:` / `newBufferWithLength:options:offset:`.
    - Emit `id<MTLFence>` (`updateFence:` / `waitForFence:`) between encoders whenever `MetalFrameCompiler` detects a heap-aliasing transition across steps.

### 2. Production Multi-Worker Enablement & Tuning

- **Bounded Auto-Sizing & CLI Overrides**:
  - Add `ResolveDefaultRendererWorkers(uint32_t hardwareThreads = std::thread::hardware_concurrency()) -> std::pair<uint32_t, uint32_t>` in `aurora/core`:
    - `cores <= 2` -> `{1, 1}`
    - `cores <= 4` -> `{2, 2}`
    - `cores >= 5` -> `prepare = clamp(cores / 4, 2, 4)`, `encode = clamp(cores / 4, 2, 4)` (leaving headroom for main thread, coordinator, compiler pool, and OS/driver threads when `prepare(N+1)` overlaps `encode(N)`).
  - Keep `RendererProvider::Create` validating `prepareWorkers` and `encodeWorkers` strictly in `[1, 64]`.
  - Apply `ResolveDefaultRendererWorkers()` in `AuroraModule::Init` and `EditorRenderer::Init`, overridden by CLI flags `--aurora-prepare-workers <N>` and `--aurora-encode-workers <N>` (`1..64`) parsed in `AuroraModule::ProcessArgs` (and forwarded to `EditorRenderer`).
  - Report active `prepareWorkers` and `encodeWorkers` on `RendererInfo`.
- **Parallel Prepare Fixes (`RendererRuntime.cpp`, `PreparedScene.cpp`, `ScenePrepareScheduler.cpp`)**:
  - Replace hardcoded `rowsPerChunk = 1024` (`RendererRuntime.cpp:170`) with adaptive chunking when `prepareWorkers > 1`: `rowsPerChunk = clamp(ceil(entityCount / (prepareWorkers * 2)), 64u, 512u)` (keeping `1024` when `prepareWorkers == 1` to avoid splitting overhead).
  - Raise `PrepareOutputConfig` capacity ceilings cleanly (`maxOutputRecords = 262144`, `maxOutputBytes = 64 MiB`, `maxParallelNodes = max(256u, prepareWorkers * 256u)`) and cap per-chunk reservation to `min(chunkRows, remainingEntities) * perEntityFactor` so editor scenes with `EnableGeometrySnapshots(true)` scale smoothly to tens of thousands of entities without false budget failure or silent serial fallback.
  - **Eliminate 1ms backpressure sleep (`RendererRuntime.cpp:198`)**: replace `std::this_thread::sleep_for(1ms)` with a condition-variable/continuation wait woken immediately when `encodingWakeup` or submission completion frees a slot (bounded safety timeout for shutdown).
- **Parallel Encode Fixes & Lock Hygiene**:
  - **DX12 custom-pass boundary batching (`D3D12FrameCompiler.cpp`)**: instead of setting `plan->coordinatorOnly = true` for the entire frame when a `FrameCustomPass` appears, split batches at each `FrameCustomPass` so custom passes record sequentially on the coordinator while all surrounding heavy raster/compute/copy batches still encode in parallel across `encodeWorkers` and submit in exact dependency order.
  - **Vulkan multi-pass parallel activation (`VulkanGraphResources.h` — `PlanVulkanDrawChunks`)**: in addition to splitting any single heavy pass (`>= 32` draws), allow distributing multiple moderate raster passes (`>= 16` draws each when `rasterPasses >= 2` and combined draws `>= 64`) onto separate secondary CB tasks across `encodeWorkers`, while preserving the inline coordinator fast path for tiny frames (`< 32` total draws).
  - **`FrameObjectCache` lock hygiene (`FrameObjectCache.h`)**: move evicted values into a local variable before unlocking `mutex` so destructor/driver teardown never executes while holding the cache lock, and track `hits`, `misses`, `evictions`, `entries` stats.

### 3. FrameGraph Telemetry, Runtime GPU Profiling Toggle & Editor UI

- **Complete GPU Pass Coverage & Batched Vulkan Readback**:
  - Add `const char *profileLabel = nullptr;` to `FrameComputePass`, `FrameCustomPass`, and `BufferImageCopyPass` (`FrozenFrameGraph.h`), and emit GPU timestamp begin/end queries for labeled passes in Vulkan and DX12.
  - Batch `VulkanProfile::Read()` (`VulkanDeviceFrameContext.cpp`) into **1** `vkGetQueryPoolResults` call covering all written timestamps for the frame.
  - Add `DeviceFrameContext::SetGpuProfilingEnabled(bool)` and `IRenderer::SetGpuProfilingEnabled(bool)` (non-destructive runtime toggle: allocate/retain timestamp query pools lazily on next slot begin if toggled on after init, and disable query emission immediately on next frame when toggled off; unsupported backends like Metal return false / no-op gracefully).
- **Structured `FrameGraphTelemetry` (`FrameExecutionTypes.h`, `RendererTypes.h`)**:
  - Attach lightweight `FrameGraphTelemetry` to `FrameCompletion` and `FrameCompleted`:
    - **Graph**: `totalPasses`, `livePasses`, `culledPasses`, `rasterPasses`, `computePasses`, `copyPasses`, `clearPasses`, `customPasses`, `drawCalls`, `computeDispatches`, `barriers`.
    - **Parallelism**: `prepareWorkers`, `encodeWorkers`, `prepareChunks`, `prepareSerialFallback`, `encodeTasks`, `encodeBatches`, `encodeSerialFallback`.
    - **CPU Timings (ms)**: `applyMs`, `prepareMs`, `buildGraphMs`, `compileMs`, `encodeWaitMs`, `submitMs`, `totalCpuMs`.
    - **Memory & Uploads**: `transientLogicalBytes`, `transientPhysicalBytes`, `transientHeapBlocks`, `transientObjectAliases`, `transientHeapAliases`, `transientEvictions`, `uploadPages`, `uploadCopyPasses`, `uploadBytes`.
    - **Caches & Descriptors**: `psoHits`, `psoMisses`, `renderPassHits`, `renderPassMisses`, `framebufferHits`, `framebufferMisses`, `framebufferEntries`, `resourceDescriptorsUsed`, `samplerDescriptorsUsed`, `descriptorSetsUsed`.
- **Editor UI Integration (`engine/sandbox/`)**:
  - Wire `EditorShell::SetFrameStats(float fps)` from `EditorRenderer`'s existing `FrameCompleted` observer (`SandboxModule.cpp`), replacing the permanent `0 fps` display.
  - Activate `ViewportOverlayFlagBit::PROFILER` (`Viewport.h:39`): register a toggle action in `EditorActionRegistry` (`view.profiler_overlay`), and render a compact live FrameGraph HUD overlay in the viewport using `UiSkin`/`UiTheme` (FPS, CPU/GPU ms, Passes live/culled, Draws, Workers & parallel tasks, Transient logical vs physical MB + aliasing savings %, Cache hit rate).
  - Register a docked **FrameGraph Profiler** panel (`profiler` in `DefaultPanels` / `SandboxModule`, toggleable via `EditorActionRegistry`) showing smoothed CPU/GPU frame time, per-pass GPU interval bars (from `FrameGpuProfile::intervals`), full `FrameGraphTelemetry` breakdown (passes, barriers, workers/parallelism, transient heap aliasing, uploads, caches), a runtime **GPU Timestamps** toggle calling `IRenderer::SetGpuProfilingEnabled(bool)`, and a live **Aliasing Mode (`Object` / `Heap`)** toggle calling `IRenderer::SetTransientAliasingMode(...)` — strictly using `UiSkin` and `UiTheme` metrics/colors.

## Risks / Trade-offs

- **Aliasing synchronization bugs (Vulkan VUIDs / DX12 Debug Layer)**: Missed WAR barriers or uninitialized RT/DS placed resources cause driver corruption or validation errors. Mitigation: explicit `HeapAliasDependency` tracking on every heap block, conservative `VkMemoryBarrier2` + DX12 `D3D12_RESOURCE_BARRIER_TYPE_ALIASING` + RT/DS `DiscardResource` on first write (including UAV), and dedicated native GPU tests exercising multi-format RT/DS/Buffer aliasing with full validation layers enabled on both `workers = 1` and `workers = 3`.
- **Steady-state `VulkanFramebufferCache` thrashing if placed images aren't cached**: Recreating placed `VulkanImage`s per frame would allocate new `mId`s and break Change 2's framebuffer cache. Mitigation: cache placed resources inside `TransientHeapBlock` keyed by `(offset, descriptor)` and explicitly test `framebufferHits > 0` and `vkCreateImage == 0` on steady-state aliased frames.
- **Worker oversubscription on low-core machines or CI**: Too many workers hurt frame times and cause contention. Mitigation: conservative core-aware cap (`prepare <= 4`, `encode <= 4`, `prepare + encode + 1 <= cores`), CLI overrides for deterministic testing, and multi-worker stress tests covering resize + cancel + multi-viewport.
- **Tiny-budget legacy transient tests (`256 B` / `512 B`)**: Existing `FrameTransientTest` cases assert exact byte accounting on single-resource graphs. Mitigation: Layer 2 heap packing activates only when >= 2 non-overlapping roots can alias (or an idle compatible heap fits `limits.bytes`), keeping single-resource tiny-budget tests backward-compatible while adding dedicated cross-descriptor heap aliasing tests.
