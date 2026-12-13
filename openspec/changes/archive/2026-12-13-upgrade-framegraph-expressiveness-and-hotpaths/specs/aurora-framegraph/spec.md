## ADDED Requirements

### Requirement: Multi-render-target raster passes and per-attachment blending

`FrameRasterPass` SHALL support declaring 0 to `MAX_COLOR_ATTACHMENTS` (8) color attachments via `colors` (`RasterColorAttachment{image, load, store, clear, view, resolve}`) while preserving single-attachment `color` compatibility (declaring both `colors` and legacy `color` SHALL be rejected with `INVALID_ARGUMENT`). All color, resolve, and depth attachments in a pass SHALL match in resolved extent and sample count and SHALL NOT alias the same physical image subresource. `RasterDraw` SHALL support per-attachment `blendStates` (either empty to broadcast `blend`, or matching the pass's color attachment count; mismatched non-empty counts SHALL be rejected). Vulkan SHALL enable `independentBlend` (or reject differing per-RT blends with `UNSUPPORTED` when unavailable), DX12 SHALL enable `IndependentBlendEnable` and bind all RTVs/resolves, and Metal SHALL apply matching write masks (`R=0x1, G=0x2, B=0x4, A=0x8`) across all active color attachments. `FrameObjectCache` pipeline keys and Vulkan render-pass subpass-merge compatibility SHALL include the complete color attachment format and blend-state list.

#### Scenario: Multi-RT raster pass with independent per-target blending
- **WHEN** a `FrameRasterPass` binds two or more color attachments of different supported formats (such as `RGBA16_SFLOAT` + `R32_SFLOAT` + `RG16_SFLOAT` + `R8_UNORM`) and a `RasterDraw` specifies distinct `BlendState` entries per attachment
- **THEN** Vulkan RenderPass, Vulkan Dynamic Rendering, DX12, and Metal compile matching pipelines, execute per-attachment load/store/clear/blend semantics, and produce identical readback values with zero validation errors

#### Scenario: Invalid MRT declarations are rejected before backend allocation
- **WHEN** a `FrameRasterPass` declares more than `MAX_COLOR_ATTACHMENTS` targets, mixes both `colors` and legacy `color`, aliases two attachments to the same subresource, mismatches attachment extents or sample counts, or provides a non-empty `blendStates` vector whose length differs from the color count
- **THEN** `AnalyzeFrameGraph` rejects the graph explicitly with `INVALID_ARGUMENT` before allocating transient resources

#### Scenario: Multi-RT MSAA color resolve
- **WHEN** a multisampled MRT `FrameRasterPass` declares distinct single-sample `resolve` targets for multiple color attachments
- **THEN** each resolved target receives its corresponding attachment's resolved pixels on Vulkan Dynamic Rendering, Vulkan RenderPass, DX12, and Metal without overwriting other attachments or failing validation

### Requirement: Read-only depth attachment with simultaneous shader sampling

`RasterDepthAttachment` SHALL support `bool readOnly = false` and `ImageLayout` SHALL define an exclusive `END` sentinel. When `readOnly` is true, `AnalyzeFrameGraph` SHALL require `load == LoadOp::LOAD`, reject `depth.resolve` and any `draw.depth.write == true`, record the depth attachment as read-only (`FrameAccessMode::READ`) without invalidating prior content spans, and allow the same image to be bound simultaneously as a read-only `SAMPLED` texture within the pass. Vulkan SHALL transition read-only depth to `VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL` and match `VkDescriptorImageInfo.imageLayout` for any co-sampled depth binding; DX12 SHALL create the DSV with `D3D12_DSV_FLAG_READ_ONLY_DEPTH` and combine `D3D12_RESOURCE_STATE_DEPTH_READ` with shader-resource states when co-sampled; Metal SHALL preserve depth contents with `depthWriteEnabled = NO`.

#### Scenario: Simultaneous depth testing and depth sampling in one pass
- **WHEN** a `FrameRasterPass` binds a populated `D32` depth image with `depth.readOnly = true`, `depth.load = LoadOp::LOAD`, `draw.depth = {.test = true, .write = false}`, and also samples that same `D32` image in the fragment shader
- **THEN** analysis accepts the pass and Vulkan Dynamic Rendering, Vulkan RenderPass, and DX12 execute both depth testing and shader sampling accurately with zero validation errors

#### Scenario: Writable depth operations rejected on read-only depth attachment
- **WHEN** a `FrameRasterPass` declares `depth.readOnly = true` together with `draw.depth.write = true`, `depth.load = LoadOp::CLEAR`, `depth.resolve`, or writable `STORAGE` access to the depth image
- **THEN** `AnalyzeFrameGraph` rejects the pass explicitly before native compilation

### Requirement: Typed ClearImagePass for color and depth subresources

`FrameGraphPass` and `FrameGraphDeclarations` SHALL provide a typed `ClearImagePass` clearing a validated `ImageSubresourceRange` of a `RENDER_TARGET` color image or `DEPTH_STENCIL` depth image without requiring a zero-draw `FrameRasterPass`. `AnalyzeFrameGraph` SHALL record `WRITE` over every subresource in `range` (defining their full content spans and participating in backward dead-pass culling). DX12 SHALL emit direct `ClearRenderTargetView`/`ClearDepthStencilView`, Vulkan SHALL clear via minimal render-pass/dynamic-rendering clear scopes preserving fast-clear metadata, and Metal SHALL emit a clear-only render pass descriptor.

#### Scenario: Color and depth subresource clears and culling
- **WHEN** a graph submits `ClearImagePass` for a specific color or depth mip/layer consumed by a downstream pass, alongside an unconsumed `ClearImagePass` with `sideEffect = false`
- **THEN** culling retains the consumed clear and discards the unconsumed clear, and Vulkan Dynamic Rendering, Vulkan RenderPass, and DX12 produce the exact cleared values on the target subresource without modifying adjacent mips or layers

### Requirement: Expanded 1/2-component color formats and raised named graph budgets

FrameGraph 2D color format validation SHALL support `R8_UNORM`, `R16_SFLOAT`, `RG16_SFLOAT`, and `RG32_SFLOAT` in addition to existing color formats, matching sampled shader component counts via `GetImageFormatInfo(format).components` and checking 32-bit float filtering on `RG32_SFLOAT`. Graph resource capacity limits SHALL be centralized in `FrozenFrameGraph.h` as named constants (`MAX_GRAPH_BUFFERS = 1024`, `MAX_GRAPH_IMAGES = 512`, `MAX_GRAPH_PASSES = 2048`, `MAX_GRAPH_EXPORTS = 512`) and respected consistently by `FrameGraphBuilder`, `FrameGraphAnalysis`, and `ResourceUploader`.

#### Scenario: Component-aware sampling of R8, R16F, RG16F, and RG32F targets
- **WHEN** a graph renders to or samples `R8_UNORM`, `R16_SFLOAT`, `RG16_SFLOAT`, or `RG32_SFLOAT` attachments
- **THEN** analysis validates shader component width and filtering legality accurately and all supported backends produce matching output

### Requirement: Lifetime-safe Vulkan image view and framebuffer caching

`VulkanImage` SHALL own a mutex-guarded `VkImageView` cache keyed by view type, aspect mask, and subresource range (reusing `defaultView` when matching and destroying all cached views before `vkDestroyImage`). `VulkanDevice` SHALL own a bounded LRU `VulkanFramebufferCache` (capacity at least 1024) keyed by device epoch, canonical render-pass content hash, dimensions, and attachment `(imageId, viewKey)` tuples; each cached framebuffer entry SHALL retain its `VulkanCachedRenderPass`, and `~VulkanImage()` SHALL synchronously invalidate all framebuffers referencing `imageId` before destroying any image view or image.

#### Scenario: Repeated frames reuse cached Vulkan views and framebuffers without dangling handles
- **WHEN** multiple frames execute identical Vulkan RenderPass / Dynamic Rendering attachments followed by transient pool eviction, imported image destruction, and swapchain recreation
- **THEN** steady-state frames reuse cached `VkImageView` and `VkFramebuffer` handles without per-frame recreation, and image destruction invalidates referencing framebuffers cleanly with zero Vulkan validation errors
