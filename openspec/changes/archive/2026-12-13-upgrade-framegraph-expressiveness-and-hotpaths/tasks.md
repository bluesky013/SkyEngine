# Tasks: Upgrade Aurora FrameGraph Expressiveness and Hot Paths (Change 2)

## 1. Shared Linear Upload Sub-Allocator & Graph Budgets

- [x] 1.1 Centralize raised graph capacity constants (`MAX_GRAPH_BUFFERS = 1024`, `MAX_GRAPH_IMAGES = 512`, `MAX_GRAPH_PASSES = 2048`, `MAX_GRAPH_EXPORTS = 512`) in `FrozenFrameGraph.h`, adopt them in `FrameGraphBuilder.cpp`, `FrameGraphAnalysis.cpp`, `ResourceUploader.cpp`, and align `FrameTransientPoolLimits::objects` / `trackedResources` defaults and existing budget tests (`FrameGraphTest.cpp`, `ImageSubresourceTest.cpp`).
- [x] 1.2 Add `FrameGraphBuilder::TryExtendTailBufferCopy` and upgrade `FrameComposer::Upload()` to sub-allocate fixed-bucket `GPU_ONLY` transient upload pages (`VERTEX | INDEX | STORAGE | TRANSFER_DST | TRANSFER_SRC`) with storage-safe alignment (`>= max(64, minStorageBufferOffsetAlignment)` for `STORAGE`, `>= 16` otherwise) and contiguous tail `BufferCopyPass` coalescing.
- [x] 1.3 Add optional `ImageLayout finalLayout = ImageLayout::SHADER_READ_ONLY` parameter to `FrameComposer::ImportPersistentImage`, add O(1) `Image*` hash lookup to `FrameComposer::ResolveImage`, and deduplicate per-frame skinning `Upload()` slices by `const RenderSkinningData*` across `SceneRenderFeature` and `SceneTsaaRenderer`.

## 2. RDG IR & Analysis: MRT, Read-Only Depth, `ClearImagePass`, and Formats

- [x] 2.1 Extend `FrozenFrameGraph.h` & `Core.h`: add `ImageLayout::END`, `RasterColorAttachment`, `FrameRasterPass::colors` + `ResolveColorAttachments` helper, `RasterDraw::blendStates`, `RasterDepthAttachment::readOnly`, and `ClearImagePass` in `FrameGraphPass` / `FrameGraphDeclarations` / `FrameGraphBuilder` / `FrameComposer` / `ForwardingFrameGraphBuildContext`.
- [x] 2.2 Update `FrameGraphAnalysis.cpp`, `FrameBindings.cpp`, and `FrameObjectCache.h`: validate MRT attachments (0..8 colors, mutual exclusion with legacy `color`, extent/sample matching, no subresource aliasing, `blendStates` count), read-only depth (`LoadOp::LOAD`, no `depth.write`, no `depth.resolve`, read-only access + simultaneous `SAMPLED` allowed), `ClearImagePass` subresource writes/culling, expanded formats (`R8_UNORM`, `R16_SFLOAT`, `RG16_SFLOAT`, `RG32_SFLOAT`) with `GetImageFormatInfo(format).components`, and MRT `RasterPipelineLess` / `RasterPipelineState` / `FramePipelineKey`.

## 3. Native Backend Lowering (Vulkan, DX12, Metal) & Vulkan View/Framebuffer Caching

- [x] 3.1 Vulkan MRT, Read-Only Depth, and `ClearImagePass`: enable `independentBlend` in `VulkanDeviceCapabilities` (with `UNSUPPORTED` check when unavailable), expand `VulkanRenderingInheritance` / `VulkanDynamicRenderingCompiler` / `VulkanRenderPassCompiler` / `VulkanGraphResources` to 0..8 color attachments & per-RT resolves, add `DEPTH_STENCIL_READ_ONLY` boundary/access + matching `VkDescriptorImageInfo.imageLayout` for co-sampled depth, and implement `ClearImagePass` lowering.
- [x] 3.2 Vulkan lifetime-safe `VkImageView` & `VkFramebuffer` caching: add mutex-guarded per-image view cache inside `VulkanImage` (reusing `defaultView`, destroyed in `~VulkanImage()`), add bounded LRU `VulkanFramebufferCache` on `VulkanDevice` retaining `VulkanCachedRenderPass` owners, and wire synchronous `InvalidateImage(mId)` at the top of `~VulkanImage()`.
- [x] 3.3 DX12 MRT, Read-Only Depth, and `ClearImagePass`: fix `D3D12PipelineState.cpp` (`IndependentBlendEnable = TRUE`), expand `D3D12RasterScope` & RTV cursor allocation to `MAX_COLOR_ATTACHMENTS` + multi-RT resolves, add `DEPTH_STENCIL_READ_ONLY` state (ORed with SRV states when co-sampled) + `D3D12_DSV_FLAG_READ_ONLY_DEPTH`, and implement direct `ClearRenderTargetView`/`ClearDepthStencilView` lowering for `ClearImagePass`.
- [x] 3.4 Metal MRT, Read-Only Depth, and `ClearImagePass`: fix `ToMetalWriteMask` bit order in `MetalState.h`, expand `MetalRasterStep` / `MetalFrameCompiler.mm` to `MAX_COLOR_ATTACHMENTS` + per-RT resolves, enforce read-only depth (`load=Load`, `store=Store`, `depthWriteEnabled=NO`), and implement clear-only render pass lowering for `ClearImagePass`.

## 4. Per-Draw Hot-Path Optimization & Pipeline Adoption

- [x] 4.1 Optimize `PassResourceBindings` & `ShaderParameters`: replace per-parameter `std::set` with 32-bit `setMask`, cache `ShaderCpuSchema` uniform-plan lookup without string-copy sorting, and add a direct whole-block `UniformData` packing fast path bypassing nested `std::map` unpack/repack.
- [x] 4.2 Optimize `SceneRenderFeature`: cache immutable per-shader material reflection slices (eliminating per-draw `SceneMaterialSchema` deep copies), hoist pass-invariant binding groups out of `BindDraws` / `BindShadowDraws` / `SceneTsaaRenderer::Motion` draw loops, and update `SceneExtensionContext::ValidateAttachments` for MRT.
- [x] 4.3 Adopt MRT, Read-Only Depth, and `ClearImagePass` in production renderers:
  - Merge `SceneTsaaRenderer::Resolve` (`FSResolve` + `FSDepth`) into 1 MRT pass (`Tsaa.slang`).
  - Merge `SceneGiRenderer::BuildProbes` (`FSIrradiance` + `FSDistance`) into 1 MRT pass (`SceneGi.slang`).
  - Merge `EnvironmentRenderFeature::Build` reduced volumetric integration (`weather.volume.transmittance` + `scattering`) into 1 MRT pass (`Environment.slang`).
  - Mark `depth.readOnly = true` in `SceneTsaaRenderer::Motion` and `ParticleRenderFeature::Build`.
  - Replace zero-draw clear passes in `SceneRenderFeature` and `SceneEnvironmentRenderer` with `ClearImagePass`.

## 5. Build & Verification

- [x] 5.1 Add unit and native GPU tests covering: >300 shared linear `Upload()` calls (consecutive, interleaved, `STORAGE` alignment, `TRANSFER_SRC` copy-from-upload), skinning upload deduplication, MRT mixed formats + independent blends + multi-RT MSAA resolve + invalid MRT rejection, simultaneous read-only depth testing & sampling (Vulkan Dynamic, Vulkan RenderPass, DX12), `ClearImagePass` color/depth/culling, expanded `R8`/`R16F`/`RG16F`/`RG32F` formats, `PassResourceBindings` whole-block fast path parity, and Vulkan `VkImageView` / `VulkanFramebufferCache` reuse & invalidation under transient eviction and image destruction.
- [x] 5.2 Run `openspec validate upgrade-framegraph-expressiveness-and-hotpaths --strict`, `CMakeSourceOwnership`, `shader_headers --check`, `git diff --check`, and full test suites (`Aurora.RHITest`, `Aurora.CoreTest`, `Aurora.PipelineTest`, `Aurora.AdaptorTest`, `Aurora.Renderer.ResourceTest`, `Aurora.Renderer.GpuSubmissionTest`, `Weather.NativeTest`) plus `SandboxEditor.exe` Vulkan + DX12 smoke verification.
