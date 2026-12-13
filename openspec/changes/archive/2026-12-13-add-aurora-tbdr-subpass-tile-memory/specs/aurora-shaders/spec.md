## ADDED Requirements

### Requirement: Slang SubpassInput compilation and target-specific reflection

`ShaderReflection` SHALL add `uint32_t inputAttachmentIndex = UINT32_MAX` to `ShaderResource`, add `ShaderNativeCategory::METAL_COLOR_ATTACHMENT` before `END`, and bump `ShaderReflection::kProtocolVersion` (updating `ShaderArtifact` validation/fingerprinting and `ShaderCacheCodec` binary serialization). `ShaderCompilerSlang` SHALL reflect `SubpassInput<T>` (`SLANG_TEXTURE_SUBPASS`, single-sample and multisampled) as `ShaderResourceType::INPUT_ATTACHMENT` with `access = READ_ONLY`, `dimension = D2`, and its authored `[[vk::input_attachment_index(N)]]` (`N < MAX_COLOR_ATTACHMENTS`). On SPIR-V, `INPUT_ATTACHMENT` SHALL emit `ShaderNativeCategory::DESCRIPTOR` with logical `(set, binding)` and exact stage liveness. On MSL, single-sample `SubpassInput<T>` SHALL compile via Slang's Metal legalization to fragment entry-point `[[color(N)]]` parameters, reflect `ShaderNativeCategory::METAL_COLOR_ATTACHMENT` with `index = N` and `space = 0` without occupying a `METAL_TEXTURE` slot, and determine fragment liveness accurately from emitted `[[color(N)]]` parameters; vertex/compute stages in the same `.slang` module SHALL compile cleanly with zero active `INPUT_ATTACHMENT` resources. Multisampled `SubpassInputMS` on MSL and any `SubpassInput` on DXIL SHALL fail compilation explicitly with a clear diagnostic.

#### Scenario: Single Slang module compiles SubpassInput to SPIR-V and MSL cleanly
- **WHEN** a `.slang` shader declaring `VSMain`, `FSMain`, and `[AuroraResource(1, 0, ...)] [[vk::binding(0, 1)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gAlbedo` is compiled for SPIR-V and MSL
- **THEN** SPIR-V `FSMain` reflects `INPUT_ATTACHMENT` (`inputAttachmentIndex = 0`, `DESCRIPTOR`, `space = 1`, `index = 0`), MSL `FSMain` emits `[[color(0)]]` and reflects `INPUT_ATTACHMENT` (`inputAttachmentIndex = 0`, `METAL_COLOR_ATTACHMENT`, `index = 0`), and `VSMain` on both targets compiles with zero active `INPUT_ATTACHMENT` bindings

#### Scenario: Unsupported SubpassInput shapes are rejected at shader compile time
- **WHEN** a shader declares `SubpassInputMS<float4>` for MSL, declares `SubpassInput<float4>` for DXIL, declares duplicate `input_attachment_index` values in one stage, or uses `input_attachment_index >= MAX_COLOR_ATTACHMENTS`
- **THEN** `ShaderCompilerSlang` rejects compilation explicitly without publishing a partial artifact

### Requirement: Dual-mode TileLocalRead shader helper and global pipeline variant keys

Aurora shader assets SHALL provide `aurora/TileLocalRead.slangh` exposing dual-mode macros controlled by `AURORA_TILE_LOCAL_READ` (color `SubpassInput<T>` / `.SubpassLoad()` / aligned `[[vk::location(tileSlot)]]` output vs `Texture2D<T>` / `.Load(...)` / dense fallback output) and `AURORA_TILE_DEPTH_LOCAL_READ` (depth `SubpassInput<float4>.SubpassLoad().x` on Vulkan vs `Texture2D<float>.Load(...)` on Metal/DX12), enabling features to share one shader source across TBDR tile-local and split-pass paths. `aurora/config/pipeline_variants.slang` SHALL declare `AURORA_TILE_LOCAL_READ` and `AURORA_TILE_DEPTH_LOCAL_READ` pipeline keys (default `0`), and `GlobalVariantLayout` SHALL provide `AppendTileLocalReadVariants(const DeviceCapability &, const GlobalVariantLayout &, ShaderVariant &)` to populate them directly from `DeviceCapability`.

#### Scenario: Dual-mode shader compiles for both tile-local and split-pass variants
- **WHEN** a fragment shader including `<aurora/TileLocalRead.slangh>` is compiled for SPIR-V `(1,1)` and `(0,0)`, MSL `(1,0)` and `(0,0)`, and (on Windows) DXIL `(0,0)`
- **THEN** tile-local color/depth inputs reflect `ShaderResourceType::INPUT_ATTACHMENT` (with MSL emitting `[[color(N)]]` for both inputs and sparse output locations), and fallback inputs reflect `ShaderResourceType::SAMPLED_IMAGE` with matching logical `(set, binding)` identity
