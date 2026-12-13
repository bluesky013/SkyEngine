## Context

Change 1 (`harden-and-simplify-framegraph`, commit `455353c2`) fixed FrameGraph correctness bugs, unified parallel encoding across Vulkan/DX12, upgraded `FrameObjectCache`/`VulkanRenderPassCache`, and retired dead wrappers. Four high-impact bottlenecks remain at `HEAD`:

1. `FrameComposer::Upload()` creates one transient `GraphBufferHandle` + one `BufferCopyPass` per call against `256`-buffer / `1024`-pass graph limits, while `SceneRenderFeature` re-uploads identical `RenderSkinningData` 2–4× per frame.
2. `FrameRasterPass` is single-color and depth-write-only, and `FrameGraphPass` lacks `ClearImagePass`, forcing duplicate fullscreen passes in TSAA/GI/Weather and 7–8 empty raster passes per frame solely to clear images.
3. Per-draw binding construction in `SceneRenderFeature` and `PassResourceBindings` performs deep `ShaderReflection` copies, per-parameter `std::set` allocations, and struct → `std::map<string, vector<byte>>` → `vector<byte>` round-trips.
4. Vulkan recreates `VkImageView` and `VkFramebuffer` objects every frame.

Change 2 resolves all four bottlenecks cleanly across RDG, `rhi/common`, Vulkan/DX12/Metal, Core graph composition, and Pipeline/Weather/Particle consumers without adding CMake targets or moving directories.

## Goals / Non-Goals

- **Goals**:
  1. Sub-allocate `FrameComposer::Upload()` into shared fixed-bucket GPU upload pages with contiguous copy coalescing, deduplicate per-frame skinning uploads, and centralize raised graph limits in `FrozenFrameGraph.h`.
  2. Support MRT (`0..8` color attachments + per-RT blend states & resolves), read-only depth attachments (allowing simultaneous depth testing and sampling), `ClearImagePass`, and expanded 1/2-component color formats uniformly across RDG analysis, Vulkan (RenderPass & Dynamic Rendering), DX12, and Metal.
  3. Adopt MRT, read-only depth, and `ClearImagePass` in `SceneTsaaRenderer`, `SceneGiRenderer`, `EnvironmentRenderFeature`, `ParticleRenderFeature`, `SceneRenderFeature`, and `SceneEnvironmentRenderer`.
  4. Eliminate per-draw `ShaderReflection` deep copies, pass-invariant group re-materialization, and `PassResourceBindings` map/set churn.
  5. Cache Vulkan `VkImageView` (per `VulkanImage`) and `VkFramebuffer` (device-level bounded LRU with `~VulkanImage()` invalidation) with zero dangling handles.
- **Non-Goals**:
  - Stencil attachments (`D24_S8`/`D32_S8`), `BlitImagePass`, and extended `RasterDraw` fixed state (`cullMode`/`depthBias`/`polygonMode`/`topology`/`viewport`), deferred to a dedicated follow-up after auditing `VulkanConversion::FromFrontFace` winding conventions.
  - Unifying `Raster*Binding` vs `Frame*Binding` or extracting `ISceneRenderExtension`/`SceneMedium.h` from `IRenderFeature.h`.
  - Real heap memory aliasing (`VMA`/`D3D12MA` Placed/`MTLHeap`), Async Compute/Copy queues, or enabling production `prepareWorkers`/`encodeWorkers > 1` (Change 3).

## Decisions

### 1. Shared Linear GPU Upload Sub-Allocator & Graph Capacity Constants

- **Named capacity constants (`FrozenFrameGraph.h`)**:
  - Replace hardcoded `256` / `1024` across `FrameGraphBuilder.cpp`, `FrameGraphAnalysis.cpp`, and `ResourceUploader.cpp` with shared constants:
    - `MAX_GRAPH_BUFFERS = 1024`, `MAX_GRAPH_IMAGES = 512`, `MAX_GRAPH_PASSES = 2048`, `MAX_GRAPH_EXPORTS = 512`.
  - Update `FrameTransientPoolLimits::objects` default (`512` → `1024`) and `DeviceFrameContextInitInfo::trackedResources` (`1024` → `2048`) so pool/tracking limits stay comfortably above graph budgets.
- **Shared linear GPU upload pages (`FrameComposer`)**:
  - Keep `FrameGraphServices::Upload(std::span<const std::byte>, BufferUsageFlags)` source-compatible (optional trailing `uint64_t alignment = 0` default parameter for callers with custom structured strides).
  - Required alignment:
    - When `usage.TestBit(BufferUsageFlagBit::STORAGE)`: `align = std::max<uint64_t>({64u, deviceLimits.minStorageBufferOffsetAlignment, requestedAlignment})` (satisfies Vulkan `minStorageBufferOffsetAlignment`, DX12 16B raw / 16B–64B structured strides such as `float4` and `Matrix4`, and Metal alignment).
    - Otherwise: `align = std::max<uint64_t>({16u, requestedAlignment})` (satisfies 4B vertex/index and 4/8B `BufferImageCopyPass` texel alignment).
  - Allocate `GPU_ONLY` transient upload pages with combined usage `VERTEX | INDEX | STORAGE | TRANSFER_DST | TRANSFER_SRC` so callers that copy from uploaded buffers (`FrameGraphCompositionTest`, `TsaaResolveNativeTest`) work identically without bucket fragmentation.
  - Page sizing: default fixed bucket `512 KiB`; uploads exceeding `512 KiB` allocate a dedicated page rounded up to the next `64 KiB` boundary. Fixed bucket sizes ensure deterministic `FrameTransientPool` reuse instead of per-size thrashing.
  - **Contiguous tail `BufferCopyPass` coalescing (no explicit `Flush()` required)**:
    - Staging writes go through `context.WriteFrameBuffer(lease, FrameBufferKind::STAGING, bytes, align)` (including alignment padding from the previous upload cursor on the active page so staging and destination byte ranges stay contiguous).
    - Add a small internal `FrameGraphBuilder::TryExtendTailBufferCopy(GraphBufferHandle src, GraphBufferHandle dst, uint64_t srcOffset, uint64_t dstOffset, uint64_t size)` helper. When `builder`'s last pass is a `BufferCopyPass` with matching `(src, dst)` whose `(srcOffset + copy.size == newSrcOffset)` and `(dstOffset + copy.size == newDstOffset)`, extend `copy.size` in-place; otherwise emit a new `BufferCopyPass` targeting the same shared page handle.
    - Back-to-back uploads (UI VB+IB, skinned draws in a pass, TSAA motion skins, particle emitters) collapse into **1 transient buffer + 1 `BufferCopyPass`**, while interleaved uploads reuse the same transient buffer handle without requiring any new `Flush()` protocol before `builder.Freeze()`.
- **Per-frame skinning upload deduplication**:
  - Cache uploaded `RasterBufferRange` per `const RenderSkinningData*` in `SceneRenderFeature` / `SceneTsaaRenderer` for the duration of a frame so opaque, shadow, TSAA motion, and overlay depth passes share a single GPU upload per unique skinning palette.
- **Persistent image final layout**:
  - Extend `ImportPersistentImage(const FramePersistentImage &, ImageLayout finalLayout = ImageLayout::SHADER_READ_ONLY)` so existing callers keep `SHADER_READ_ONLY` by default while future compute/storage persistent images can declare `GENERAL`.

### 2. Multi-Render-Target (MRT), Read-Only Depth, `ClearImagePass`, and Formats

- **MRT IR design (`FrozenFrameGraph.h`)**:
  - Add `struct RasterColorAttachment`:
    ```cpp
    struct RasterColorAttachment {
        GraphImageHandle                  image;
        LoadOp                            load  = LoadOp::CLEAR;
        StoreOp                           store = StoreOp::STORE;
        ClearValue                        clear{};
        RasterAttachmentView              view;
        std::optional<RasterColorResolve> resolve;
    };
    ```
  - On `FrameRasterPass`, preserve existing single-attachment fields (`color`, `load`, `store`, `clear`, `colorView`, `colorResolve`) for source compatibility while adding `std::vector<RasterColorAttachment> colors` (or normalized helper `ResolveColorAttachments(const FrameRasterPass&)`). Contract: `colors` and legacy single `color` are mutually exclusive (`INVALID_ARGUMENT` if both populated); total color attachments `<= MAX_COLOR_ATTACHMENTS` (8); depth-only passes have 0 color attachments and valid `depth`. All attachments in a pass must share identical resolved `(extent, sampleCount)`, and no two color/resolve/depth attachments may alias the same physical image subresource.
  - On `RasterDraw`, preserve `BlendState blend` and add `std::vector<BlendState> blendStates`: when `blendStates.empty()`, `blend` applies to attachment 0 (or all color attachments when `colors.size() <= 1`); when `colors.size() > 1`, either `blendStates.size() == colors.size()` (per-RT blends) or `blendStates.empty()` (uniform `blend` broadcast to all RTs). Reject mismatched non-empty `blendStates.size() != colorCount`.
  - Update `RasterPipelineLess`, `RasterPipelineState`, and `FramePipelineKey` (`FrameObjectCache.h`) to hash/compare all `colorCount` attachment formats and `blendStates[0..colorCount-1]`.
  - **Backend MRT enablement & bug fixes**:
    - **Vulkan**: Enable `VkPhysicalDeviceFeatures::independentBlend` in `VulkanDeviceCapabilities` (fail explicitly with `UNSUPPORTED` if per-RT blends differ on a device lacking `independentBlend`). Expand `VulkanRenderingInheritance` (`std::array<VkFormat, MAX_COLOR_ATTACHMENTS>` + `colorAttachmentCount`), `VulkanDynamicRenderingCompiler` (`VkRenderingAttachmentInfo colors[8]`), and `VulkanRenderPassCompiler` (dynamic attachment vectors up to `8 color + 8 resolve + depth + depthResolve = 18`, subpass merge comparing full color attachment lists).
    - **DX12**: Fix `D3D12PipelineState.cpp` (`bs.IndependentBlendEnable = TRUE` whenever `blendStates.size() > 1` and any blend differs, or unconditionally `TRUE` since `bs.RenderTarget[0..N-1]` are all explicitly populated!). Expand `D3D12RasterScope` to hold `uint32_t targetCount`, `std::array<D3D12_CPU_DESCRIPTOR_HANDLE, MAX_COLOR_ATTACHMENTS>`, `load[8]`, `clear[8]`, allocate contiguous RTV slots via a running cursor across live passes, and call `OMSetRenderTargets(scope.targetCount, scope.targets.data(), FALSE, ...)`. Emit independent `D3D12ColorResolveStep`s per resolved color attachment.
    - **Metal**: Fix `ToMetalWriteMask` bit-order bug in `MetalState.h` (`0x01=Red, 0x02=Green, 0x04=Blue, 0x08=Alpha` matching Vulkan/DX12 `ColorWriteMaskFlagBit`). Populate all `MAX_COLOR_ATTACHMENTS` color attachments and resolves in `MetalRasterStep` and `MetalFrameCompiler.mm`.
    - **Scene extensions**: Update `SceneExtensionContext::ValidateAttachments` in `SceneRenderFeature.cpp` to inspect every color attachment in `ResolveColorAttachments(pass)` so MRT extensions cannot clobber shared scene targets destructively.
- **Read-Only Depth Attachment (`RasterDepthAttachment::readOnly`)**:
  - Add `bool readOnly = false;` to `RasterDepthAttachment`, and add `END` sentinel to `ImageLayout` (`Core.h`).
  - **RDG analysis rules**:
    - When `depth.readOnly == true`: require `depth.load == LoadOp::LOAD`, reject `depth.resolve.has_value()`, reject any `draw.depth.write == true` in the pass, and require `depth.store == StoreOp::STORE` (or treat store as no-op without invalidating content spans).
    - Record read-only depth ONLY in `access.reads` (`FrameAccessMode::READ`, `FrameImageUseKind::DEPTH_ATTACHMENT`), NOT `access.writes`.
    - Relax the same-pass depth feedback check (`binding.image == raster.depth->image`) ONLY when `depth.readOnly == true` and the binding is read-only `SAMPLED` (still reject writable `STORAGE` or color-attachment feedback!).
  - **Backend lowering**:
    - **Vulkan**: Add `ImageLayout::DEPTH_STENCIL_READ_ONLY` to `ImageAccess`/`ImageBoundary` (`VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | LATE_FRAGMENT_TESTS_BIT | FRAGMENT_SHADER_BIT`, `VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | SHADER_SAMPLED_READ_BIT`). In `VulkanGraphResources::ResolveBindings`, when a sampled image matches the pass's read-only depth image, set `VkDescriptorImageInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL` (satisfying Vulkan VUIDs for simultaneous depth test + sampling).
    - **DX12**: Map `ImageLayout::DEPTH_STENCIL_READ_ONLY` to `D3D12_RESOURCE_STATE_DEPTH_READ` (combining with `PIXEL_SHADER_RESOURCE | NON_PIXEL_SHADER_RESOURCE` when simultaneously sampled in the same pass). Create DSV with `D3D12_DSV_FLAG_READ_ONLY_DEPTH` (via `D3D12Image::CreateDSV(..., bool readOnly)`).
    - **Metal**: Bind depth with `loadAction = MTLLoadActionLoad`, `storeAction = MTLStoreActionStore` (preserving contents on TBDR), enforce `depthWriteEnabled = NO`, and verify `MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead` when simultaneously sampled.
- **`ClearImagePass`**:
  - Add to `FrozenFrameGraph.h` and `FrameGraphDeclarations`:
    ```cpp
    struct ClearImagePass {
        GraphImageHandle          image;
        ImageSubresourceRange     range{0, 1, 0, 1};
        ClearValue                color{};
        float                     depth       = 1.f;
        bool                      sideEffect  = false;
        const char               *profileLabel = nullptr;
    };
    ```
  - **Contract**: Targets a valid `RENDER_TARGET` (color format) or `DEPTH_STENCIL` (depth format) image; single or multi-mip/layer range validated within `mipLevels`/`arrayLayers`. Analysis records `WRITE` over every subresource in `range` (defining their full content spans and participating in backward culling identically to raster clear).
  - **Backend lowering** (consistent `RENDER_TARGET` / `DEPTH_STENCIL` usage across all 3 APIs, preserving hardware fast clears):
    - **DX12**: Transitions each subresource in `range` to `RENDER_TARGET` or `DEPTH_WRITE`, allocates transient RTV/DSV handle, and emits `ClearRenderTargetView` / `ClearDepthStencilView` directly (no PSO, no `OMSetRenderTargets`, no viewport/scissor).
    - **Vulkan Dynamic Rendering**: Transitions to `COLOR_ATTACHMENT_OPTIMAL` / `DEPTH_STENCIL_ATTACHMENT_OPTIMAL` and emits minimal empty `vkCmdBeginRendering` (`LOAD_OP_CLEAR`, `STORE_OP_STORE`) + `vkCmdEndRendering` per subresource (preserving DCC/HTILE fast-clear without requiring `TRANSFER_DST`).
    - **Vulkan RenderPass**: Uses a cached clear-only `VkRenderPass` + cached `VkFramebuffer` (reusing the new `VulkanFramebufferCache`) per subresource.
    - **Metal**: Minimal `MTLRenderPassDescriptor` with `MTLLoadActionClear` + `MTLStoreActionStore` per subresource.
- **Expanded 2D Color Formats**:
  - Add `R8_UNORM`, `R16_SFLOAT`, `RG16_SFLOAT`, `RG32_SFLOAT` to `ColorFormat()` in `FrameGraphAnalysis.cpp`.
  - Update sampled component compatibility check (`FrameGraphAnalysis.cpp`) to read `GetImageFormatInfo(format).components` (`1`, `2`, `4`) instead of assuming only `1` or `4` components, and add `RG32_SFLOAT` to `ValidateFrameFormatFeatures`'s 32-bit float filtering check.
- **Production Pipeline Adoption**:
  - **`SceneTsaaRenderer::Resolve`**: Merge `scene.tsaa.resolve` (`FSResolve`) and `scene.tsaa.depth` (`FSDepth`) into a single 2-RT MRT pass (`SV_Target0` history color + `SV_Target1` history linear depth), deleting `depthShader` and eliminating 27 redundant texture taps per pixel.
  - **`SceneGiRenderer::BuildProbes`**: Merge `scene.gi.irradiance` (`FSIrradiance`) and `scene.gi.visibility` (`FSDistance`) into a single 2-RT MRT pass (`SV_Target0` irradiance + `SV_Target1` distance moments), halving ray texture reads.
  - **`EnvironmentRenderFeature::Build`**: Merge `weather.volume.transmittance` and `weather.volume.scattering` (`reduced` path) into a single 2-RT MRT pass (`FSIntegrate`), halving volumetric raymarching steps.
  - **`SceneTsaaRenderer::Motion` & `ParticleRenderFeature::Build`**: Mark `depth.readOnly = true` (since `draw.depth.write == false`), eliminating unnecessary `DEPTH_WRITE` transitions.
  - **`SceneRenderFeature` & `SceneEnvironmentRenderer`**: Replace zero-draw clear passes (`scene.tsaa.reactive.clear`, fallback shadow depth clear, inactive LUT clears, missing IBL clears) with `ClearImagePass`.

### 3. Per-Draw Hot-Path Optimization (`PassResourceBindings` & `SceneRenderFeature`)

- **Cached per-shader material reflection (`SceneRenderFeature`)**:
  - Replace per-draw `SceneMaterialSchema(shader, parameters)` deep copy of `ShaderReflection` with a small per-feature cache keyed by `(const Shader*, shaderId/weak_ptr)` storing the pre-filtered material-set `ShaderReflection` + pre-resolved parameter name table, validating parameter overrides without copying vectors/strings.
- **Hoist pass-invariant binding groups**:
  - Pre-materialize pass-invariant groups (`global` set 0, `pass` set 1, `lighting`, `environment`, `gi`) once per pass (keyed by target set schema/shader compatibility) in `SceneRenderFeature::BindDraws`, `BindShadowDraws`, and `SceneTsaaRenderer::Motion`, so the per-draw loop only materializes per-draw sets (`batch`, `material`, `surface`, `skinning`).
- **Lean `PassResourceBindings::ApplyTransaction` & `ShaderUniformPlan` lookup**:
  - Replace per-parameter `std::set<uint32_t>` in `ApplyTransaction` with a 32-bit `uint32_t setMask` bitmask (sets `0..3` require zero heap allocation).
  - Cache `ShaderCpuSchema` fingerprints/plans by immutable static schema identity (`const ShaderCpuSchema*` for static reflection schemas from generated `*.slangh` headers, falling back to content hash without sorting/copying `std::string`s).
  - Add a **direct whole-block fast path**: when a uniform block is supplied exclusively via `UniformData<T>` (no partial named `Data()` field overrides targeting that block), encode the contiguous struct directly into the target byte layout via the cached `ShaderUniformPlan` and write to `WriteUniform`, bypassing `ShaderParameterTransaction`'s nested `std::map<std::string, ShaderDataValue>` disassemble/reassemble round-trip and avoiding duplicate `ShaderParameterTransaction` construction on cache miss.
- **O(1) `FrameComposer::ResolveImage`**:
  - Maintain an `unordered_map<Image*, GraphImageHandle>` alongside `FrameComposer::images` so per-draw texture lookup is O(1) instead of linear scan.

### 4. Lifetime-Safe Vulkan `VkImageView` & `VkFramebuffer` Caching

- **`VkImageView` cache owned by `VulkanImage`**:
  - Add a small mutex-guarded cache (`std::vector<CachedView>` or `std::unordered_map<ViewKey, VkImageView>`) inside `VulkanImage` keyed by `{VkImageViewType, VkImageAspectFlags, baseMip, mipCount, baseLayer, layerCount}`.
  - `VulkanImage::GetOrCreateView(...)` returns `defaultView` directly when the requested range/type matches, otherwise looks up or creates & caches a `VkImageView`.
  - `~VulkanImage()` destroys all cached views *before* `vmaDestroyImage`/`vkDestroyImage`.
  - `VulkanGraphResources::ImageView()` queries `VulkanImage::GetOrCreateView(...)` directly instead of allocating/destroying a `VulkanGraphImageView` every frame; `FrameResourceBindings` keeps `ImagePtr` alive until GPU retirement so cached `VkImageView`s remain valid for the entire GPU lifetime.
- **`VulkanFramebufferCache` owned by `VulkanDevice`**:
  - Bounded LRU cache (capacity `1024`) on `VulkanDevice`, destroyed *before* `renderPassCache` and `transientPool` in `~VulkanDevice()`.
  - Key: `{epoch, renderPassContentHash, width, height, layers, attachmentCount, std::array<AttachmentViewKey, 18>}` where each `AttachmentViewKey` records `{imageId, viewType, aspectMask, baseMip, mipCount, baseLayer, layerCount}`.
  - Value: `std::shared_ptr<VulkanCachedFramebuffer>` retaining `std::shared_ptr<VulkanCachedRenderPass>` (guaranteeing `VkRenderPass` outlives `VkFramebuffer` on cache eviction) and destroying `VkFramebuffer` in its destructor.
  - Reverse index `std::unordered_map<uint64_t, std::vector<Key>>` keyed by `VulkanImage::GetId()`; `~VulkanImage()` calls `device.GetFramebufferCache().InvalidateImage(mId)` *before* destroying views or the `VkImage`. Since GPU work referencing `VulkanImage` has already retired before `~VulkanImage()`, every referencing `VkFramebuffer` is destroyed immediately with zero dangling handles across transient eviction, imported image release, and swapchain recreation.

## Risks / Trade-offs

- **MRT shader & test parity across Vulkan/DX12/Metal**: Merging `SceneTsaaRenderer::Resolve`, `SceneGiRenderer::BuildProbes`, and `EnvironmentRenderFeature::Build` changes shader outputs from single `SV_Target` to `struct FSOut { float4 a : SV_Target0; float4 b : SV_Target1; }`. Mitigation: verify bit-exact (within existing tolerances) readback parity on Vulkan Dynamic, Vulkan RenderPass, and DX12 with GPU validation enabled across `TsaaResolveNativeTest`, `Aurora.PipelineTest`, and `Weather.NativeTest`, and validate MSL compilation.
- **Shared upload page & `BufferCopyPass` coalescing**: Coalescing tail copies changes pass counts when tests submit consecutive `Upload()` calls. Mitigation: preserve single-upload behavior (`livePasses == 2` in `FrameGraphCompositionTest`), add explicit tests for >300 uploads exceeding the old 256 limit, interleaved upload + pass + upload, and copy-from-uploaded-buffer (`TRANSFER_SRC`).
- **Vulkan `VkFramebuffer` cache destruction ordering**: If `VulkanFramebufferCache::InvalidateImage` ran after `vkDestroyImageView`, Vulkan validation would report `VUID-vkDestroyImageView-imageView-01026`. Mitigation: call `InvalidateImage(mId)` at the very top of `~VulkanImage()` before destroying cached views or `defaultView`, and add a native Vulkan RenderPass test covering transient eviction + imported image destroy + swapchain resize with validation enabled.
- **DX12 `D3D12_DSV_FLAG_READ_ONLY_DEPTH` + simultaneous SRV**: Requires the D3D12 resource to be created with `DXGI_FORMAT_R32_TYPELESS` (`SAMPLED | DEPTH_STENCIL` already does this in `D3D12Image.cpp`) and transitioned to `D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE`. Mitigation: add an explicit native DX12 + Vulkan test that depth-tests AND samples the same `D32` image in one raster pass with validation enabled.

## Verification Plan

- Build all modified libraries, RHI backend DLLs (`Aurora.Vulkan`, `Aurora.DX12`), `Aurora.Render`, `Weather.Render`, `Particle.Render`, `SandboxModule`, and test targets on Windows (VS 2022 Debug).
- Add targeted unit + native GPU tests for every Change 2 capability:
  - **Shared linear upload**: >300 consecutive and interleaved `Upload()` calls (`VERTEX`/`INDEX`/`STORAGE`/`TRANSFER_SRC`) succeeding within a handful of transient buffers/copies, storage alignment verification, skinning palette dedup, and raised named graph limits.
  - **MRT**: 2-RT and 4-RT passes with mixed formats (`RGBA16_SFLOAT` + `R32_SFLOAT` + `RG16_SFLOAT` + `R8_UNORM`), per-RT independent `BlendState` (enabled on RT0, disabled/additive on RT1), per-RT `LoadOp`/`StoreOp`/`ClearValue`, multi-RT MSAA color resolve, invalid MRT rejection (duplicate aliasing, mismatched extent/sampleCount, >8 RTs, mismatched `blendStates`), and end-to-end TSAA / GI / Weather MRT readbacks.
  - **Read-only depth**: Simultaneous depth test (`write = false`) + fragment shader `Sample`/`Load` of the same `D32` image on Vulkan Dynamic, Vulkan RenderPass, and DX12 with zero validation errors; rejection of `readOnly = true` combined with `draw.depth.write = true`, `LoadOp::CLEAR`, or `depth.resolve`.
  - **`ClearImagePass`**: Color and depth subresource clears (including non-zero mip/layer and dead-clear culling) on Vulkan Dynamic, Vulkan RenderPass, and DX12.
  - **Hot paths & Vulkan caches**: `PassResourceBindings` whole-block fast path parity with named-field overrides, `SceneRenderFeature` cached material reflection parity, Vulkan `VkImageView` reuse count & `VulkanFramebufferCache` hit/eviction/invalidation under transient eviction and image destruction with Vulkan validation enabled.
- Run `CMakeSourceOwnership`, `shader_headers --check`, `openspec validate upgrade-framegraph-expressiveness-and-hotpaths --strict`, `Aurora.RHITest`, `Aurora.CoreTest`, `Aurora.PipelineTest`, `Aurora.AdaptorTest`, `Aurora.Renderer.ResourceTest`, `Aurora.Renderer.GpuSubmissionTest` (incl. TSAA tests), `Weather.NativeTest`, and `SandboxEditor.exe` smoke run on Vulkan + DX12.
