# Proposal: Harden and Simplify Aurora FrameGraph (Change 1)

## Why

A full code audit of the Aurora FrameGraph stack (RDG interface/analysis, Core graph composition, `rhi/common`, and Vulkan/DX12/Metal backend compilers — ~11,000+ LOC) uncovered:

1. **Critical/High correctness & cross-backend parity bugs**:
   - DX12 hardcodes `DXGI_FORMAT_R8G8B8A8_UNORM` in MSAA color resolve, emits duplicate subresource transitions in a single `ResourceBarrier()` call for aliased transients, discards rendered pixels on `LoadOp::DONT_CARE` + later partial copy, and maps `ImageLayout::GENERAL` to `COMMON` instead of `UNORDERED_ACCESS`.
   - Both Vulkan and DX12 force end-of-frame `GENERAL`/`COMMON` transitions on transient images (causing full-pipeline stalls and DCC/HTILE decompression right before discard).
   - `FrameGraphAnalysis` skips descriptor/format-vs-usage validation on imported resources, allows `ComputeIndirectDispatch` (potentially 0 workgroups) to cull upstream clears, and misses intra-pass `STORAGE` read/write hazards while falsely rejecting `INDIRECT` + `STORAGE` on one buffer.
   - `SceneRenderFeature` creates a fresh native `Sampler` per draw call (risking Vulkan `maxSamplerAllocationCount` exhaustion) and drops submeshes `1..N-1` in TSAA `overlay.depth`.
   - Same-lease retry/cancel state machines diverge across Vulkan/DX12/Metal, leak worker command lists and descriptors on retry, and mask `DEVICE_LOST` as `SUBMIT_REJECTED`.
2. **Per-frame GPU/CPU churn & fragile caches**:
   - `FrameObjectCache` uses an O(N) `std::list` (capacity 128) and compiles PSOs while holding a global mutex; `VulkanRenderPassCache` uses a monotonic identity that orphans PSOs on eviction; query pools, framebuffers, image views, and immutable device capability probes are re-allocated every frame.
3. **Accumulated bloat & triplicated backend plumbing (~1,200–1,500 LOC)**:
   - Zero-production-caller legacy compatibility/test wrappers (`ClientViewport`, `RenderViewport`, `DeviceFrameDispatcher`, `RasterShaderResolver`, unused `PassResourceBindings::Apply` overload, unused `PreparedRasterView::pins`, virtual `Fullscreen()` plumbing) and duplicated Vulkan/DX12/Metal compile shells, parallel dispatchers, and binding validation layers increase maintenance cost and drive cross-backend drift.

Fixing these defects and simplifying the foundation first avoids multiplying technical debt before introducing MRT, sub-allocated uploads, real heap aliasing, or async compute in later changes.

## What Changes

- **Backend correctness & parity (Vulkan / DX12 / Metal)**:
  - Fix DX12 MSAA color resolve format, aliased transient barrier batching, `LoadOp::DONT_CARE` / multi-subresource `imageReady` tracking, and `ImageLayout::GENERAL` mapping.
  - Skip end-of-frame `Finish()` transitions on transient resources in Vulkan and DX12 while tracking last-used state on pooled transient entries.
  - Unify scissor fallback, `STORAGE_BUFFER_DYNAMIC` raster validation, `BGRA8` copy support, Vulkan `VK_QUERY_RESULT_WAIT_BIT` readback, and `ValidateFrameFormatFeatures` safety.
- **RDG analysis & Core graph soundness**:
  - Validate imported buffer sizes and imported image descriptors/format-vs-usage uniformly with transients.
  - Fix `ValidatePassKinds` (allow disjoint `INDIRECT` + `STORAGE`/`UNIFORM`, reject conflicting intra-pass `STORAGE` hazards) and stop `ComputeIndirectDispatch` from culling upstream writes.
  - Fix `PassResourceBindings` inactive-uniform `declaredBlocks` lookup, `FrameFeatureRegistry` tombstone eviction and throwing `.at()`, `PreparedRaster` unchecked `std::get`, exclusive `END` enum boundaries, `SceneRenderFeature` sampler caching and multi-submesh `overlay.depth`, and preserve `SKY_ENABLE_RESOURCE_NAME` debug names.
- **Unified async encoding, parallel architecture & lease retry FSM**:
  - Replace per-frame `TaskDispatcher`/`std::future` fan-out in `FrameEncodingDispatcher` with lightweight atomic work-pulling (`<= workerCount` jobs via `ThreadPool::ScheduleBatch` single bounded wakeup), add `SetEncodingWakeup` -> `FramePacketQueue::Wake()` event-driven wakeup in `CpuRenderCoordinator`/`RendererRuntime` (eliminating 1–15ms poll stalls and Frame N starvation), unify `slot.issued` / retry / `Cancel` / `DEVICE_LOST` handling, roll back descriptors/scratch on post-compile discard, and lift DX12's whole-frame `coordinatorOnly` restriction for compute passes (keeping Custom passes coordinator-only).
  - Refactor DX12 worker partitions to share one `ID3D12CommandAllocator` per `(slot, worker)` (plus dedicated coordinator serial partition), coalesce tasks into cost-weighted coarse contiguous command-list batches (`<= min(maxRecordings, workers * 2)`), separate `const noexcept` parallel encoding from serial custom encoding (eliminating mutable `encodeError`), and deduplicate per-command-list descriptor-heap/RT/PSO/root-sig binds.
  - Upgrade Vulkan parallel recording to adaptive draw chunking with mixed inline/secondary execution (small `< 32`-draw passes run inline in primary CB; heavy passes scale cleanly within `maxRecordingsPerSlot` instead of failing large scenes with `OUT_OF_MEMORY`), switch worker secondary pools to `VK_COMMAND_POOL_CREATE_TRANSIENT_BIT`, add `<= 1` task inline fast paths on both Vulkan and DX12, and align post-barrier GPU timestamp placement across all three backends.
- **Cache & per-frame allocation hygiene**:
  - Upgrade `FrameObjectCache` to hash-indexed LRU (capacity >= 2048) compiling outside the map lock; key `VulkanRenderPassCache` by content hash; move query pools/heaps and device capability probes out of per-frame hot paths; batch `vkUpdateDescriptorSets`; fix `FrameTransientPool` byte estimation and LRU eviction.
- **Targeted simplification & dead-code retirement**:
  - Decouple `DirectFrameContext` into a standalone thin class (fixing Metal `WaitIdle` and eliminating dead pools in `BackendFrameContext` / DX12 explicit mode).
  - **BREAKING (legacy test-only surfaces)**: Retire zero-production-caller `ClientViewport`, `RenderViewport`, `DeviceFrameDispatcher`, `RasterShaderResolver`, unused `PassResourceBindings::Apply(RasterDraw&, span)`, and virtual `Fullscreen()` plumbing (replaced with a free helper).
  - Share common non-raster lowering/chunking helpers between `VulkanRenderPassCompiler` and `VulkanDynamicRenderingCompiler` (keeping both compilers and encoders distinct), share `BackendFrameContext::Compile()` shell and common draw checks across Vulkan/DX12/Metal, consolidate `MaterializeParameters` duplicate validation, and shrink `SceneExtensionContext` forwarding boilerplate.

## Capabilities

### Modified Capabilities
- `aurora-framegraph`: Enforce uniform imported/transient resource validation, sound indirect-compute culling and intra-pass hazard checks, transient finish-barrier elision, exact DX12 MSAA resolve/aliased-barrier/DONT_CARE semantics, unified lease retry/cancel/error-code FSM, atomic work-pulling parallel encoding with adaptive chunking, DX12 shared-allocator coarse batching, Vulkan mixed inline/secondary recording, event-driven coordinator wakeup, hash-LRU PSO/RenderPass caching, and per-slot query/capability reuse.
- `aurora-renderer`: Add native sampler caching, remove redundant `MaterializeParameters` validation and unused `PreparedRasterView::pins`, fix `FrameFeatureRegistry` tombstones and non-throwing lookups, replace virtual `Fullscreen()` with a free helper, and retire `RasterShaderResolver`.
- `aurora-pipeline`: Fix multi-submesh `scene.tsaa.overlay.depth` matching, reduce `SceneExtensionContext` forwarding boilerplate, and retire zero-production-caller `RenderViewport`/`ClientViewport` compatibility surfaces.

## Non-Goals (Deferred to Change 2 & Change 3)

- Multi-Render-Target (MRT), Stencil, read-only depth attachments, `ClearImage`/Blit passes, or expanded raster pipeline state (Change 2).
- Shared linear GPU upload sub-allocator replacing per-`Upload()` transient buffers, or refactoring `SceneRenderFeature` / decoupling weather/TSAA types from `IRenderFeature.h` (Change 2).
- True GPU heap memory aliasing (`VMA` / `D3D12MA` Placed / `MTLHeap` interval coloring) and Async Compute / Copy queues (Change 3).
- Metal hardware acceptance (remains pending physical Apple hardware; MSL/ObjC++ compilation and static parity are maintained).

## Impact

- Affected targets (no new targets, no directory moves): `Core`, `CoreTest`, `Aurora.RHI.Static`, `Aurora.FrameBackend.Static`, `Aurora.Vulkan`, `Aurora.DX12`, `Aurora.Metal`, `Aurora.Core.Static`, `Aurora.Pipeline.Static`, and their existing unit/native test binaries (`CoreTest`, `Aurora.RHITest`, `Aurora.CoreTest`, `Aurora.PipelineTest`, `Aurora.Renderer.ResourceTest`, `Aurora.Renderer.GpuSubmissionTest`, `Weather.NativeTest`).
- Expected net code reduction of ~1,000–1,400 LOC after removing dead wrappers and consolidating duplicated Vulkan/DX12/Metal compile/dispatch plumbing.
