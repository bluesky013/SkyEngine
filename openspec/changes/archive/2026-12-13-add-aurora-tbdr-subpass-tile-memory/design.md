## Context

SkyEngine's bundled Slang 2026.19 (`build_3rd/*/slang`) natively supports `SubpassInput<T>` with `[[vk::input_attachment_index(N)]]` on both SPIR-V (`OpTypeImage ... SubpassData` + `InputAttachmentIndex`) and Metal (`slang-ir-metal-legalize.cpp:legalizeSubpassInputsForMetal()` lowers `SubpassInput<T>` directly into a fragment entry-point parameter `T name [[color(N)]]`). Meanwhile, Aurora's `VulkanRenderPassCache` already hashes `pInputAttachments` and `pPreserveAttachments`, Vulkan's descriptor pools already include `VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT`, and MoltenVK 1.4.334 on macOS advertises `VK_KHR_dynamic_rendering_local_read`.

However, four structural gaps prevent TBDR tile-memory residency today:

1. **Acquire-before-Merge ordering**: `FrameTransientPool::Acquire()` allocates physical DRAM/heap backing before native pass merging, preventing Memoryless derivation.
2. **Slang MSL metadata subtlety**: Slang's `legalizeSubpassInputsForMetal()` deletes the `SubpassInput` `IRGlobalParam` at `slang-emit.cpp:2363`, *before* `collectMetadata()` runs at line `2868`. Therefore `metadata->isParameterLocationUsed()` reports `false` for `SubpassInput` on MSL even when the fragment shader actively reads `[[color(N)]]`.
3. **Slot alignment difference between Vulkan and Metal**: Vulkan separates `pColorAttachments` (indexed by `SV_Target{k}`) and `pInputAttachments` (indexed by `input_attachment_index(m)`), whereas Metal programmable blending maps BOTH `SV_Target{k}` and `input_attachment_index(k)` onto the single `MTLRenderPassDescriptor.colorAttachments[k]` array (`[[color(k)]]`) and cannot fetch depth attachments via `[[color(N)]]`.
4. **No shared pre-acquire pass planner**: Pass reordering, Attachment Union construction, tile memory budget checking, dead-store `StoreOp::DONT_CARE` elision, and Memoryless eligibility must live in one pure, backend-parameterized planner before `FrameTransientPool::Acquire()`.

## Goals / Non-Goals

### Goals
- Single-source Slang shaders using `SubpassInput<T>` (plus `TileLocalRead.slangh` for `AURORA_TILE_LOCAL_READ=0/1` fallback) compiling cleanly to SPIR-V and MSL without SPIRV-Cross or fragile MSL rewriting.
- Pre-acquire `RenderPassPlanner` delivering dependency-safe pass clustering, Attachment Union merging, tail MSAA resolve merging, tile budget auto-splitting, liveness dead-store `StoreOp::DONT_CARE`, and zero-DRAM auto-Memoryless derivation.
- Full native TBDR execution on Vulkan RenderPass2, Vulkan Dynamic Rendering (`VK_KHR_dynamic_rendering_local_read`), and Metal (`MTLRenderCommandEncoder` merging + Apple GPU programmable blending), with zero validation warnings/errors.
- Deterministic, explicit `FrameErrorCode::UNSUPPORTED` fallback on hardware lacking tile-local read (DX12, non-Apple Mac GPUs, Vulkan Dynamic Rendering without `local_read`).

### Non-Goals
- Runtime automatic rewriting of arbitrary `Texture2D` shaders into `SubpassInput` shaders (high-level render features explicitly select `AURORA_TILE_LOCAL_READ=1` vs `0` based on `DeviceCapability` / `DeviceFeature`).
- Multisampled per-sample `SubpassInputMS` on Metal (Metal does not support per-sample framebuffer fetch; rejected cleanly at compile time on MSL).
- Depth attachment programmable blending on Metal (Metal `[[color(N)]]` reads color attachments only; depth stays on `depth.readOnly` split pass or linear-depth memoryless color slot).
- Tile shaders (`MTLTileRenderPipelineDescriptor`) or pixel local storage extensions (`GL_EXT_shader_pixel_local_storage`); deferred to a future change if needed.

## Decisions

### Decision 1: Slang `SubpassInput` Reflection & MSL Liveness
- **Choice**: Add `uint32_t inputAttachmentIndex = UINT32_MAX` to `ShaderResource` and `ShaderNativeCategory::METAL_COLOR_ATTACHMENT` to `ShaderNativeCategory`; bump `ShaderReflection::kProtocolVersion` from `1` to `2` and serialize `inputAttachmentIndex` in `ShaderCacheCodec` and `ShaderArtifact` fingerprints.
- **MSL Liveness Workaround**: Because Slang removes the `SubpassInput` global parameter during `legalizeSubpassInputsForMetal()` before `collectMetadata()`, `ShaderCompilerSlang` checks `isParameterLocationUsed(DescriptorTableSlot, ...)` on SPIR-V, and on MSL (`stage == FS`) inspects the emitted MSL fragment entry-point parameter list for `[[color(N)]]` (matching `inputAttachmentIndex == N`) to determine exact active usage. For non-FS stages (`VS`, `CS`), `SubpassInput` is never active (and Slang's entry-point DCE removes unused globals before legalization, verified by `SlangSpikeTest`).
- **Metal Binding Behavior**: `ShaderNativeCategory::METAL_COLOR_ATTACHMENT` does NOT consume a `[[texture(k)]]` slot and emits zero `setFragmentTexture:` calls; `MetalResourceGroup` / `MetalFrameCompiler` only validates that the bound logical `INPUT_ATTACHMENT` matches the merged render pass's `colorAttachments[N]`.

### Decision 2: `RasterInputAttachment` IR & `colorLocalRead` Contract
- **Choice**: Add `RasterInputAttachment{uint32_t slot; GraphImageHandle image; RasterAttachmentView view;}` and `std::vector<RasterInputAttachment> inputAttachments;` to `FrameRasterPass`, plus `FrameImageBindingKind::INPUT_ATTACHMENT` and `FrameImageUseKind::INPUT_ATTACHMENT`.
- **In-Place Read-Modify-Write vs Cross-Subpass Read**:
  - Cross-subpass read: Pass 0 writes `GBuffer0` as a color (or depth) attachment; Pass 1 declares `GBuffer0` in `pass.inputAttachments` at `slot = N` and binds it in `draw.groups` with `FrameImageBindingKind::INPUT_ATTACHMENT`. `GBuffer0` is NOT in Pass 1's `colors`.
  - In-place programmable blending (RMW): Pass 1 declares `Target` in BOTH `pass.colors` (with `LoadOp::LOAD`) AND `pass.inputAttachments` at `slot = N`, and sets `pass.colorLocalRead = true`. Without `colorLocalRead = true`, aliasing a pass's own writable color attachment in `inputAttachments` is rejected as an illegal feedback loop.
  - Legacy `colorLocalRead = true` without `inputAttachments` continues to require `LoadOp::LOAD` and remains explicitly `UNSUPPORTED` on backends without self-local-read (preserving existing negative test contracts while enabling real in-place local read when `inputAttachments` are bound).

### Decision 3: Pre-Acquire `RenderPassPlanner` Pipeline
Compilation order becomes:
```
AnalyzeFrameGraph(graph)
  -> RenderPassPlanner::Plan(data, analysis, policy)
       1. SchedulePassesForLocality (topological clustering respecting RAW/WAR/WAW + sideEffect)
       2. BuildMergedRenderPasses (Attachment Union, subpass indices, preserve lists,
                                   tail MSAA resolve merge, tile budget auto-split,
                                   dead-store StoreOp::DONT_CARE elision)
       3. DeriveMemorylessImages (pass-confined transient attachments with !LOAD & DONT_CARE)
  -> FrameTransientPool::Acquire(data, analysis, epoch, plan.memorylessMask)
  -> Native Backend Lowering (Vulkan RP2 / Vulkan Dynamic LocalRead / Metal / DX12)
```
- **Memoryless Eligibility Invariants**: A transient image `i` is marked memoryless iff:
  1. `policy.supportsMemoryless` is true (`Vulkan`: `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT`; `Metal`: `MTLGPUFamilyApple1+`);
  2. `data.images[i].transient == true` and `i` is NOT in `data.exports`;
  3. Every live pass touching `i` belongs to the **same single** `PlannedRenderPass` AND every use is an attachment/resolve/input-attachment use (no `SAMPLED`, `STORAGE`, `TRANSFER_SRC`, `TRANSFER_DST`, or external `ClearImagePass`);
  4. The attachment's folded `LoadOp != LoadOp::LOAD` and folded `StoreOp == StoreOp::DONT_CARE`.
- **Memoryless Pool Isolation**: `FrameTransientPool` allocates memoryless images with `ImageUsageFlagBit::TRANSIENT` (stripping non-attachment usage bits if any were declared on transient descriptors—only keeping `RENDER_TARGET` / `DEPTH_STENCIL` / `INPUT_ATTACHMENT` + `TRANSIENT`), bypasses `TransientHeapPlanner` (0 DRAM bytes charged to `physicalFrameBytes`), and caches them separately by descriptor so normal DRAM pool entries never collide with memoryless backing.
- **Transient `INPUT_ATTACHMENT` Usage Derivation**: For transient images referenced in `inputAttachments`, `FrameTransientPool` automatically includes `ImageUsageFlagBit::INPUT_ATTACHMENT` on the allocated backing without mutating caller-authored `FrozenFrameGraph` descriptors; backend descriptor checks accept this derived `INPUT_ATTACHMENT` / `TRANSIENT` delta on transient resources while still strictly checking imported images.

### Decision 4: Backend Merge Policies (Vulkan vs Metal)
| Policy Field | Vulkan RenderPass2 | Vulkan Dynamic LocalRead | Metal Apple GPU | Metal IMR (Intel/AMD) | DX12 |
|---|---|---|---|---|---|
| `allowSubpassMerge` | `true` | `true` (if ext) / `false` | `true` | `true` (same-pass / no local read) | `false` |
| `allowInputAttachments` | `true` | `hasLocalRead` | `true` | `false` | `false` |
| `allowDepthInputAttachment` | `true` | `hasLocalRead` | `false` | `false` | `false` |
| `allowIndependentOutputRemapping` | `true` | `true` | `false` | `false` | `false` |
| `allowTailResolveMerge` | `true` | `false` | `true` | `true` | `false` |
| `supportsMemoryless` | `hasLazilyAllocated` | `hasLazilyAllocated` | `true` | `false` | `false` |
| `maxTileColorBytesPerPixel` | `0` (or mobile limit) | `0` (or mobile limit) | `64` (Apple4+) / `32` (Apple1–3) | `0` | `0` |

- **Metal Slot Consistency (`allowIndependentOutputRemapping = false`)**: When merging subpasses on Metal, each subpass's color outputs at index `k` must map to union color slot `k` (or sparse `colors` matching union slot `k`), and each `RasterInputAttachment{slot}` must map to union color slot `slot`. Unused union color slots in a subpass receive `writeMask = 0` (`MTLColorWriteMaskNone`) in that subpass's `MetalGraphicsPipeline`! If a graph uses conflicting slot indices on Metal (e.g., `SV_Target0` writes attachment B while `input_attachment_index(0)` reads attachment A where `A != B`), Metal rejects the conflicting slot layout cleanly (or cannot merge without remapping; explicit `UNSUPPORTED` when an `inputAttachment` cannot stay in-tile!).
- **Vulkan Dynamic Rendering Local Read**: Guarded cleanly behind `#ifdef VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME` so builds against Vulkan 1.3 SDK headers without the 1.4/KHR header still compile cleanly (reporting `supportsDynamicRenderingLocalRead = false`).

### Decision 5: Dead-Store Elision & External Dependency Tightening
- **Dead-Store Elision**: `FrameGraphAnalysis` computes whether each `(passIndex, imageIndex, subresource)` has any subsequent reader or graph export. For any **transient** attachment whose content is dead after the **final subpass** of its `PlannedRenderPass`, `RenderPassPlanner` lowers its folded `StoreOp` to `StoreOp::DONT_CARE` (incrementing `telemetry.elidedStoreOps`), unless it is a read-only depth attachment (handled via `VK_ATTACHMENT_STORE_OP_NONE` on Vulkan and TBDR `DontCare` on Metal).
- **Vulkan External Dependencies**: Replace unconditional `VK_PIPELINE_STAGE_ALL_COMMANDS_BIT` / `VK_ACCESS_MEMORY_READ|WRITE_BIT` external dependencies on `VulkanRenderPassCompiler` with tight attachment-stage scopes (`COLOR_ATTACHMENT_OUTPUT` / `EARLY_FRAGMENT_TESTS | LATE_FRAGMENT_TESTS`), because `step.before` and `finalBarriers` already emit exact `vkCmdPipelineBarrier2` synchronization.

## Risks / Trade-offs

- **Risk**: `ShaderReflection::kProtocolVersion` bump invalidates existing on-disk shader caches.
  - *Mitigation*: Expected and desired—prevents stale cached artifacts lacking `inputAttachmentIndex` from deserializing corrupt data; all shader cache unit tests will be verified and updated where needed.
- **Risk**: Intel Mac development host lacks Apple GPU (`feature.framebufferFetch == false`), so live Metal programmable blending (`[[color(N)]]`) execution cannot run on Intel GPU hardware.
  - *Mitigation*: (1) Live-verify Slang `SubpassInput` → MSL `[[color(N)]]` emission & reflection in `SlangSpikeTest`; (2) Live-verify Metal multi-pass `MTLRenderCommandEncoder` merging + Attachment Union + `writeMask=0` + dead-store `DontCare` + explicit `UNSUPPORTED` gating for `inputAttachments` under `MTL_DEBUG_LAYER=1` on Intel Mac; (3) Live-verify FULL end-to-end GPU deferred subpass readback on BOTH **Vulkan RenderPass2** AND **Vulkan Dynamic Rendering Local Read** (`MoltenVK 1.4.334`) under full Vulkan Validation Layers; (4) Cover Apple GPU `RenderPassPlanner` memoryless + tile budget + programmable blending slot lowering with comprehensive unit tests.
- **Risk**: Pass clustering could accidentally violate an implicit dependency if an edge is missed.
  - *Mitigation*: Derive the scheduler DAG strictly from `FrameGraphAnalysis`'s exact per-resource/subresource `reads`/`writes` (RAW, WAR, WAW) plus `sideEffect` total-order fences, and verify bit-exact equivalence against unclustered execution across unit and GPU tests.
