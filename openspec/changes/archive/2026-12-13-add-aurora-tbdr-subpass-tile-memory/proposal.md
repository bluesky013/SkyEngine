## Why

Aurora FrameGraph now supports MRT, read-only depth, `ClearImagePass`, and dual-mode (`OBJECT`/`HEAP`) transient DRAM aliasing, yet tile-based deferred rendering (TBDR) GPUs (Apple Silicon / iOS Metal, Mali / Adreno / PowerVR Vulkan) still suffer unnecessary DRAM traffic and bandwidth spikes:

1. `FrameTransientPool::Acquire()` executes before native render-pass merging, so transient intermediate targets (e.g., GBuffer / MSAA color & depth) cannot be derived as zero-DRAM memoryless attachments (`MTLStorageModeMemoryless` / `VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT` + `VMA_MEMORY_USAGE_GPU_LAZILY_ALLOCATED`).
2. `FrameRasterPass` lacks typed pixel-local input attachment declarations (`RasterInputAttachment`), and `ShaderCompilerSlang` does not yet reflect `SubpassInput<T>` (`[[vk::input_attachment_index(N)]]`) to Vulkan `DESCRIPTOR` and Metal `[[color(N)]]` (`METAL_COLOR_ATTACHMENT`), blocking single-source deferred/composite shaders across Vulkan Subpass and Metal Programmable Blending.
3. Vulkan RenderPass2 only merges identical-attachment passes without resolves, emits heavy `ALL_COMMANDS` external dependencies, and never populates `pInputAttachments` or `pPreserveAttachments`; Vulkan Dynamic Rendering lacks `VK_KHR_dynamic_rendering_local_read`; Metal never merges consecutive raster passes into a single `MTLRenderCommandEncoder`.
4. Dead transient attachment stores still default to `StoreOp::STORE` unless callers manually set `StoreOp::DONT_CARE`, flushing unused tile contents back to DRAM.

## What Changes

- **Unified `SubpassInput` shader & reflection ABI (`aurora-shaders`)**:
  - Extend `ShaderResource` with `inputAttachmentIndex`, add `ShaderNativeCategory::METAL_COLOR_ATTACHMENT`, update `ShaderArtifact` validation/fingerprinting and `ShaderCacheCodec` binary serialization (`kProtocolVersion` bump).
  - Extend `ShaderCompilerSlang` to reflect `SLANG_TEXTURE_SUBPASS` for SPIR-V (`DESCRIPTOR`) and MSL (`METAL_COLOR_ATTACHMENT`, leveraging Slang 2026.19's `legalizeSubpassInputsForMetal` lowering to fragment `[[color(N)]]`), while explicitly rejecting `SubpassInput` on DXIL and multisampled `SubpassInputMS` on MSL.
  - Add shared `aurora/TileLocalRead.slangh` dual-mode macro header (`AURORA_TILE_LOCAL_READ=1` → `SubpassInput.SubpassLoad()`, `0` → `Texture2D.Load()`).
- **Typed pixel-local IR, pass scheduling, and pre-acquire planning (`aurora-framegraph`)**:
  - Add `FrameImageBindingKind::INPUT_ATTACHMENT`, `FrameImageUseKind::INPUT_ATTACHMENT`, and `RasterInputAttachment{slot, image, view}` on `FrameRasterPass`; extend `DeviceCapability` (`supportsMemoryless`, `supportsDynamicRenderingLocalRead`, `maxTileColorBytesPerPixel`) and `FrameGraphTelemetry` (merged render passes/subpasses, memoryless image count & saved bytes, elided store ops).
  - Extend `FrameGraphAnalysis` to validate input attachments, shader `INPUT_ATTACHMENT` bindings, dead-store liveness, and explicit RAW/WAR/WAW + `sideEffect` pass dependency edges.
  - Introduce pure backend-parameterized `RenderPassPlanner` in `Aurora.FrameBackend.Static` running **before** `FrameTransientPool::Acquire()`: dependency-respecting pass clustering, Attachment Union merging (including tail MSAA resolve merging and tile memory budget auto-splitting), liveness auto-`StoreOp::DONT_CARE`, and automatic Memoryless derivation (`FrameTransientPool` zero-DRAM allocation for pass-confined transient attachments).
- **Native TBDR backends**:
  - **Vulkan RenderPass2**: Attachment Union, `pInputAttachments`, `pPreserveAttachments`, tail color/depth MSAA resolves, `VK_DEPENDENCY_BY_REGION_BIT` subpass dependencies, tight non-`ALL_COMMANDS` external dependencies, and secondary command buffer compatibility.
  - **Vulkan Dynamic Rendering**: optional `VK_KHR_dynamic_rendering_local_read` negotiation, merged single `vkCmdBeginRendering` scope with `VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ`, `BY_REGION` `vkCmdPipelineBarrier2`, `vkCmdSetRenderingAttachmentLocationsKHR` / `vkCmdSetRenderingInputAttachmentIndicesKHR`, and matching pipeline/inheritance `pNext` chains.
  - **Metal**: single `MTLRenderCommandEncoder` merging with Attachment Union, per-subpass `writeMask = 0` on non-written union slots, Apple GPU (`framebufferFetch`) programmable blending via `[[color(N)]]` with zero texture bindings and automatic `MTLStorageModeMemoryless`, plus clean `UNSUPPORTED` rejection on non-Apple IMR GPUs when `inputAttachments` / `colorLocalRead` are requested.
  - **DX12**: apply liveness auto-`StoreOp::DONT_CARE` while preserving explicit `UNSUPPORTED` for tile-local `inputAttachments` / `colorLocalRead`.
- No new CMake targets, modules, or third-party dependencies.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `aurora-shaders`: `SubpassInput<T>` reflection (`inputAttachmentIndex`, `METAL_COLOR_ATTACHMENT`), SPIR-V/MSL lowering and liveness tracking, serialization protocol bump, and `TileLocalRead.slangh` dual-mode abstraction.
- `aurora-framegraph`: `RasterInputAttachment` IR & validation, pre-acquire `RenderPassPlanner` (clustering, Attachment Union, tile budget splitting, dead-store elision, auto-memoryless), Vulkan RenderPass2 Subpass & `VK_KHR_dynamic_rendering_local_read`, Metal merged `MTLRenderCommandEncoder` & Apple GPU programmable blending, and TBDR telemetry.

## Impact

- `engine/aurora/rhi/interface`: `Core.h`, `Device.h`, `ShaderReflection.h`, `ShaderArtifact.cpp`, `FrozenFrameGraph.h`, `FrameGraphAnalysis.{h,cpp}`, `FrameExecutionTypes.h`.
- `engine/aurora/core`: `ShaderCacheCodec.cpp`.
- `engine/aurora/shader`: `ShaderCompilerSlang.cpp`, `SlangSpikeTest.cpp`, `engine/aurora/assets/shaders/aurora/TileLocalRead.slangh`.
- `engine/aurora/rhi/common`: `RenderPassPlanner.{h,cpp}`, `FrameTransientPool.{h,cpp}`, `FrameObjectCache.h`.
- `engine/aurora/rhi/vulkan`: `VulkanDeviceCapabilities.h`, `VulkanFunctions.h`, `VulkanDevice.{h,cpp}`, `VulkanImage.cpp`, `VulkanPipelineState.{h,cpp}`, `VulkanGraphResources.{h,cpp}`, `VulkanRenderPassCompiler.cpp`, `VulkanDynamicRenderingCompiler.cpp`.
- `engine/aurora/rhi/metal`: `MetalDevice.mm`, `MetalMSLSlots.h`, `MetalResourceGroup.mm`, `MetalEncoder.mm`, `MetalFrameCompiler.{h,mm}`, `MetalDeviceFrameContext.mm`.
- `engine/aurora/rhi/dx12`: `D3D12FrameCompiler.cpp`.
