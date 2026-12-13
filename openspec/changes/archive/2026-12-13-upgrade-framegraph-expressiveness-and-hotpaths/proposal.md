# Proposal: Upgrade Aurora FrameGraph Expressiveness and Hot Paths (Change 2)

## Why

Following Change 1 (`harden-and-simplify-framegraph`), four architectural bottlenecks still cap Aurora's rendering capabilities and CPU/GPU efficiency:

1. **Per-Upload Transient Exhaustion**: `FrameComposer::Upload()` allocates a new transient `GraphBufferHandle` and `BufferCopyPass` on every call against hardcoded `256`-buffer / `1024`-pass graph limits; skinned draws upload identical bone palettes 2–4× per frame and hit OOM around ~60–80 skinned meshes.
2. **Single-Color / Writable-Only Raster Model**: `FrameRasterPass` lacks MRT, read-only depth, and `ClearImagePass`, forcing TSAA (`resolve` + `depth`), GI (`irradiance` + `visibility`), Weather (`volume.transmittance` + `volume.scattering`), and Particle passes to duplicate full-screen raymarching/sampling passes and run 7–8 zero-draw raster passes just to clear images.
3. **Per-Draw CPU Reflection & Binding Churn**: `SceneRenderFeature` deep-copies `ShaderReflection` and re-materializes pass-invariant sets on every draw, while `PassResourceBindings` unpacks/repacks uniform structs through nested `std::map` trees and per-binding `std::set` allocations.
4. **Per-Frame Vulkan View / Framebuffer Churn**: `VulkanGraphResources` and `VulkanRenderPassCompiler` create and destroy `VkImageView` and `VkFramebuffer` objects every frame instead of caching them safely with image lifetimes.

## What Changes

- **Shared Linear GPU Upload Sub-Allocator & Raised Graph Budgets**:
  - Sub-allocate `FrameComposer::Upload()` slices inside shared fixed-bucket `GPU_ONLY` transient upload pages (`VERTEX | INDEX | STORAGE | TRANSFER_DST | TRANSFER_SRC`) with storage-safe alignment (`>= max(64, minStorageBufferOffsetAlignment)` for `STORAGE`, `>= 16` otherwise) and contiguous tail `BufferCopyPass` coalescing.
  - Deduplicate per-frame skinning palette uploads by `const RenderSkinningData*` in `SceneRenderFeature` / `SceneTsaaRenderer`, and centralize raised graph capacity constants (`MAX_GRAPH_BUFFERS = 1024`, `MAX_GRAPH_IMAGES = 512`, `MAX_GRAPH_PASSES = 2048`, `MAX_GRAPH_EXPORTS = 512`) in `FrozenFrameGraph.h`.
  - Allow optional `ImageLayout finalLayout = ImageLayout::SHADER_READ_ONLY` on `ImportPersistentImage`.
- **MRT, Read-Only Depth, `ClearImagePass`, and Expanded Color Formats**:
  - Extend `FrameRasterPass` to support 0..`MAX_COLOR_ATTACHMENTS` (8) color attachments (each with its own `LoadOp`, `StoreOp`, `ClearValue`, `RasterAttachmentView`, and optional `RasterColorResolve`) and per-attachment `BlendState` on `RasterDraw` (enabling `independentBlend` on Vulkan, `IndependentBlendEnable = TRUE` on DX12, and fixing `ToMetalWriteMask` bit order on Metal).
  - Add `readOnly` support to `RasterDepthAttachment` (plus `ImageLayout::END` sentinel) with `DEPTH_STENCIL_READ_ONLY` barrier/descriptor layout support across Vulkan, DX12 (`D3D12_DSV_FLAG_READ_ONLY_DEPTH` + `DEPTH_READ | SRV`), and Metal, allowing simultaneous depth-testing and depth sampling in the same pass.
  - Add first-class `ClearImagePass` to `FrameGraphPass` / `FrameGraphDeclarations` (clearing declared `RENDER_TARGET` or `DEPTH_STENCIL` subresources cleanly across Vulkan, DX12, and Metal without empty draw passes).
  - Expand validated 2D color formats with `R8_UNORM`, `R16_SFLOAT`, `RG16_SFLOAT`, and `RG32_SFLOAT` using `GetImageFormatInfo(format).components` for shader component matching.
  - Adopt MRT in `SceneTsaaRenderer::Resolve` (merging `resolve` + `depth`), `SceneGiRenderer::BuildProbes` (merging `irradiance` + `visibility`), and `EnvironmentRenderFeature::Build` (merging `weather.volume.transmittance` + `scattering`); adopt read-only depth in `SceneTsaaRenderer::Motion` and `ParticleRenderFeature::Build`; adopt `ClearImagePass` for TSAA reactive clear and fallback shadow/LUT/IBL clears.
- **Per-Draw Binding & Reflection Hot-Path Optimization**:
  - Cache immutable per-shader material reflection slices and parameter lookup indices in `SceneRenderFeature` (eliminating per-draw `ShaderReflection` deep copies) and hoist pass-invariant binding groups (`global`, `pass`, `lighting`, `environment`, `gi`) out of per-draw loops.
  - Optimize `PassResourceBindings::ApplyTransaction` with a 32-bit `setMask` (removing per-parameter `std::set`), cached `ShaderCpuSchema` uniform-plan lookup without string-copy sorting, and a direct whole-block packing fast path bypassing nested `std::map` unpack/repack; index `FrameComposer::ResolveImage` with an O(1) hash map.
- **Lifetime-Safe Vulkan `VkImageView` & `VkFramebuffer` Caching**:
  - Own a mutex-guarded `VkImageView` cache directly inside `VulkanImage` (reusing `defaultView` when matching and destroying all views in `~VulkanImage()` before `vkDestroyImage`).
  - Add a bounded LRU `VulkanFramebufferCache` on `VulkanDevice` retaining `VulkanCachedRenderPass` owners and invalidated synchronously via reverse `imageId` index in `~VulkanImage()` (eliminating per-frame creation and dangling handles).

## Capabilities

### Modified Capabilities
- `aurora-framegraph`: Multi-render-target (MRT) raster passes with per-attachment blend states, read-only depth attachments with simultaneous sampling, first-class `ClearImagePass`, expanded 1/2-component unorm/float color formats, raised named graph resource limits, and lifetime-safe Vulkan `VkImageView`/`VkFramebuffer` caching.
- `aurora-renderer`: Shared linear GPU upload page sub-allocation with contiguous copy coalescing, optional persistent image final layout, O(1) image resolution, and allocation-lean `PassResourceBindings` whole-block materialization.
- `aurora-pipeline`: Cached per-shader material reflection slices, hoisted pass-invariant draw groups, per-frame skinning upload deduplication, single-pass MRT TSAA resolve/GI probe integration, read-only depth motion passes, and `ClearImagePass` adoption.

## Non-Goals (Deferred to Follow-Up Changes)

- Stencil attachments (`D24_S8`/`D32_S8` dual-aspect content tracking), `BlitImagePass`, and expanded `RasterDraw` fixed state (`cullMode`, `depthBias`, `polygonMode`, `primitiveTopology`, per-draw `viewport`) — kept separate to audit `VulkanConversion::FromFrontFace` and cross-API parity cleanly.
- Unifying `Raster*Binding` vs `Frame*Binding` structs and moving weather/TSAA domain types out of `IRenderFeature.h`.
- Real GPU heap memory aliasing (`VMA`/`D3D12MA` Placed/`MTLHeap`), Async Compute/Copy queues, and production `prepareWorkers`/`encodeWorkers > 1` rollout (Change 3).
- Metal physical hardware acceptance (MSL/ObjC++ compilation and static parity remain maintained).

## Impact

- Affected targets (no new targets, no directory moves): `Aurora.RHI.Static`, `Aurora.FrameBackend.Static`, `Aurora.Vulkan`, `Aurora.DX12`, `Aurora.Metal`, `Aurora.Core.Static`, `Aurora.Pipeline.Static`, `Weather.Render.Static`, `Particle.Render.Static`, and existing unit/native test binaries (`Aurora.RHITest`, `Aurora.CoreTest`, `Aurora.PipelineTest`, `Aurora.Renderer.ResourceTest`, `Aurora.Renderer.GpuSubmissionTest`, `Weather.NativeTest`).
