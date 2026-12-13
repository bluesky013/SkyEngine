## Milestone 1: Unified Shader & Reflection (`aurora-shaders`)

- [x] 1.1 Extend `ShaderReflection.h` (`ShaderResource::inputAttachmentIndex`, `ShaderNativeCategory::METAL_COLOR_ATTACHMENT`, bump `kProtocolVersion`), update `ShaderArtifact.cpp` validation/fingerprinting/merge and `ShaderCacheCodec.cpp` serialization.
- [x] 1.2 Extend `ShaderCompilerSlang.cpp` to reflect `SLANG_TEXTURE_SUBPASS` for SPIR-V (`DESCRIPTOR`) and MSL (`METAL_COLOR_ATTACHMENT` with emitted `[[color(N)]]` liveness detection), rejecting DXIL `SubpassInput` and MSL `SubpassInputMS`.
- [x] 1.3 Update Metal descriptor/slot plumbing (`MetalMSLSlots.h`, `MetalResourceGroup.mm`, `MetalEncoder.mm`) so `METAL_COLOR_ATTACHMENT` uses no texture slot and emits no `setFragmentTexture:`.
- [x] 1.4 Add `engine/aurora/assets/shaders/aurora/TileLocalRead.slangh` dual-mode (`AURORA_TILE_LOCAL_READ=0/1`) helper.
- [x] 1.5 Add `SlangSpikeTest` tests covering single-module `VSMain`+`FSMain` `SubpassInput`→SPIR-V & MSL (`[[color(N)]]`), dual-mode `TileLocalRead.slangh`, and negative DXIL/MS/invalid-index cases; verify `Aurora.ShaderTest` & `Aurora.CoreTest`.

## Milestone 2: FrameGraph IR, Pre-Acquire `RenderPassPlanner`, & Auto-Memoryless (`aurora-framegraph` + `rhi/common`)

- [x] 2.1 Extend `DeviceCapability` (`supportsMemoryless`, `supportsDynamicRenderingLocalRead`, `maxTileColorBytesPerPixel`), `FrozenFrameGraph.h` (`FrameImageBindingKind::INPUT_ATTACHMENT`, `FrameImageUseKind::INPUT_ATTACHMENT`, `RasterInputAttachment`, `FrameRasterPass::inputAttachments`), and `FrameGraphTelemetry` (TBDR metrics).
- [x] 2.2 Extend `FrameGraphAnalysis` to validate `inputAttachments`, shader `INPUT_ATTACHMENT` draw bindings, self-RMW (`colorLocalRead`) rules, per-pass dead-store liveness, and explicit pass dependency edges (RAW/WAR/WAW + `sideEffect`).
- [x] 2.3 Implement pure `RenderPassPlanner.{h,cpp}` in `Aurora.FrameBackend.Static` (topological clustering, Attachment Union merging, tail MSAA resolve, tile memory budget auto-split, dead-store `DONT_CARE`, auto-Memoryless derivation).
- [x] 2.4 Update `FrameTransientPool.{h,cpp}` to accept `memorylessMask` and derived transient `INPUT_ATTACHMENT` usage (isolating zero-DRAM memoryless images from `TransientHeapPlanner`), and update `VulkanImage.cpp` memoryless allocation guard.
- [x] 2.5 Add comprehensive `RenderPassPlannerTest` unit tests (clustering across independent compute, 3-subpass `pPreserveAttachments`, tail resolve merge, Apple/Mobile tile budget auto-split, dead-store `DONT_CARE`, auto-Memoryless 0 DRAM bytes, Metal slot consistency & depth-input rejection).

## Milestone 3: Vulkan RenderPass2 Subpass & `VK_KHR_dynamic_rendering_local_read`

- [x] 3.1 Negotiate `VK_KHR_dynamic_rendering_local_read` and load `vkCmdSetRenderingAttachmentLocationsKHR` / `vkCmdSetRenderingInputAttachmentIndicesKHR` in `VulkanDeviceCapabilities.h`, `VulkanFunctions.h`, `VulkanDevice.{h,cpp}` (with `#ifdef` guard for older 1.3 SDK headers), and detect `supportsMemoryless` from `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT`.
- [x] 3.2 Refactor `VulkanRenderPassCompiler.cpp` & `VulkanGraphResources.{h,cpp}` to run `RenderPassPlanner` before `Acquire()`, emit Attachment Union `VkRenderPassCreateInfo2` (`pInputAttachments`, `pPreserveAttachments`, tail resolves, `BY_REGION` subpass deps, tight external deps), bind `VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT`, and preserve parallel secondary recording.
- [x] 3.3 Update `VulkanDynamicRenderingCompiler.cpp` & `VulkanPipelineState.{h,cpp}` (`FrameObjectCache.h` pipeline key) to run `RenderPassPlanner` before `Acquire()` and support merged `VK_KHR_dynamic_rendering_local_read` scopes (`VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ`, `BY_REGION` `vkCmdPipelineBarrier2`, dynamic location/input remapping, matching PSO & inheritance `pNext`).
- [x] 3.4 Add live Vulkan GPU tests (both RenderPass2 AND Dynamic Rendering Local Read, serial + parallel) for 2-subpass Slang `SubpassInput` deferred shading, 3-subpass `pPreserveAttachments`, in-place `colorLocalRead` programmable blending, depth input attachment, tail MSAA resolve merge, and intervening compute clustering — verified with zero Vulkan Validation Layer errors.

## Milestone 4: Metal Merged RenderPass, Apple GPU Programmable Blending, DX12 Wiring, & Full Verification

- [x] 4.1 Populate `MetalDevice` TBDR capabilities (`supportsMemoryless`, `maxTileColorBytesPerPixel`).
- [x] 4.2 Refactor `MetalFrameCompiler.{h,mm}` & `MetalDeviceFrameContext.mm` to run `RenderPassPlanner` before `Acquire()`, merge compatible subpasses into one `MTLRenderCommandEncoder` with Attachment Union + per-subpass `writeMask = 0` + dead-store `DontCare` + Apple GPU `MTLStorageModeMemoryless` + `[[color(N)]]` programmable blending, and emit explicit `UNSUPPORTED` on non-Apple GPUs for `inputAttachments` / `colorLocalRead`.
- [x] 4.3 Wire dead-store elision & TBDR telemetry in `D3D12FrameCompiler.cpp` (preserving explicit `UNSUPPORTED` for `inputAttachments` / `colorLocalRead`).
- [x] 4.4 Add native Metal GPU tests (multi-pass single-encoder merge + `writeMask=0` + dead-store `DontCare` + telemetry + non-Apple `UNSUPPORTED` gating) verified with `MTL_DEBUG_LAYER=1`.
- [x] 4.5 Unify Fetch/Append interface: expose `DeviceCapability::{supportsTileLocalRead,supportsDepthTileLocalRead,tileLocalReadRequiresAlignedSlots}`, replace `FrameRasterPass::colorLocalRead` with Fetch+Append (`HasColorLocalRead()`), support explicit sparse `RasterColorAttachment::slot` across planner/Vulkan/Metal, add `AURORA_TILE_LOCAL_READ`/`AURORA_TILE_DEPTH_LOCAL_READ` pipeline variant keys (`AppendTileLocalReadVariants`), add `PassResourceBindings::Fetch`, and implement `FrameSubpassChain` with automatic non-TBDR split + Ping-Pong lowering.
- [x] 4.6 Add `FrameSubpassChainTest`, `GlobalVariantLayoutTest` tile-variant coverage, `SlangSpikeTest` header/MSL/SPIR-V coverage, and live dual-path Vulkan sparse-slot `Fetch` + `Fetch+Append` GPU test (`UnifiedSparseColorSlotChainWithFetchAndFetchAppend`); run full build, `run_shader_package_tests.py`, `CMakeSourceOwnership`, and all 18 CTest suites; wait for explicit user confirmation before archive/commit.
