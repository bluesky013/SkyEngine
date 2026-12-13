# Proposal: Upgrade FrameGraph Heap Aliasing, Production Multi-Worker Execution, and Telemetry (Change 3A)

## Why

After Change 1 and Change 2 hardened FrameGraph correctness, MRT, read-only depth, shared linear uploads, and Vulkan view/framebuffer caching, three structural performance and observability bottlenecks remain:

1. `FrameTransientPool` only aliases transient resources with identical descriptors; non-overlapping render targets of different formats or resolutions cannot share physical GPU memory, inflating transient VRAM usage.
2. Production hosts (`AuroraModule` and `EditorRenderer`) still run with `prepareWorkers = 1` and `encodeWorkers = 1`; meanwhile hardcoded prepare chunk sizes (`1024`), a 1ms backpressure sleep spin, DX12 whole-frame serialization on `FrameCustomPass`, and Vulkan's per-pass heavy threshold leave multi-worker execution under-utilized.
3. FrameGraph pass counts, barrier/aliasing savings, cache hit rates, worker parallelism, and CPU/GPU stage timings are either uncollected or hidden behind headless CLI logs, leaving editor status-bar FPS at `0` and `ViewportOverlayFlagBit::PROFILER` unwired.

## What Changes

- **True Cross-Descriptor Transient Heap Aliasing**: Add a backend-neutral `TransientMemoryHeap` interface on `Device`, a deterministic interval-packing `TransientHeapPlanner` in `rhi/common`, and pooled heap-backed placed resource caches across Vulkan (`VMA`), DX12 (`D3D12MA` Tier 1/2), and Metal (`MTLHeapTypePlacement`) layered cleanly beneath existing same-descriptor reuse, with explicit aliasing barriers and zero steady-state view/framebuffer churn.
- **Production Multi-Worker Enablement & Tuning**: Add bounded core-aware default worker sizing and `--aurora-prepare-workers`/`--aurora-encode-workers` CLI overrides, expose effective worker counts in `RendererInfo`, fix adaptive prepare chunking and geometry-snapshot output budgets, replace the 1ms backpressure sleep with wakeup-driven waiting, fix DX12 `FrameCustomPass` whole-frame serialization and Vulkan multi-pass parallel activation, and fix `FrameObjectCache` eviction-under-lock.
- **FrameGraph Telemetry & Editor Profiler UI**: Add `profileLabel` and GPU timestamp support to `FrameComputePass`, `FrameCustomPass`, and `BufferImageCopyPass`, batch Vulkan timestamp query reads, support dynamic runtime GPU profiling toggling, surface structured `FrameGraphTelemetry` (graph structure, CPU/GPU timings, parallelism, heap aliasing savings, upload coalescing, cache stats) via `FrameCompleted`, and wire live status-bar FPS, the `ViewportOverlayFlagBit::PROFILER` HUD overlay, and a docked FrameGraph Profiler panel in the editor.

## Capabilities

### Modified Capabilities
- `aurora-framegraph`: Add cross-descriptor transient heap aliasing, backend aliasing synchronization barriers, improved parallel encode activation/lock hygiene, and full-pass FrameGraph telemetry & runtime GPU profiling toggle.
- `aurora-renderer`: Add bounded production multi-worker defaults/CLI overrides, adaptive prepare chunking & wakeup-driven backpressure, and runtime telemetry/profiling toggle export.
- `editor-viewport`: Wire live status-bar frame stats, the `ViewportOverlayFlagBit::PROFILER` HUD overlay, and a docked FrameGraph Profiler panel via `EditorActionRegistry` and `UiSkin`/`UiTheme`.

## Impact

- **Touched modules**: `engine/aurora/rhi/{interface,common,vulkan,dx12,metal}`, `engine/aurora/core`, `engine/aurora/adaptor`, `engine/sandbox/{core,render,shell,widgets}`.
- **No new CMake targets or directory moves**; `Async Compute / Transfer` remains deferred to Change 3B, and `RasterDraw` fixed-state / `BlitImagePass` / Stencil remain deferred to Change 2.5.
