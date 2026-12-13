## ADDED Requirements

### Requirement: Shared linear GPU upload page sub-allocation

`FrameComposer::Upload()` SHALL sub-allocate uploaded ranges from shared fixed-bucket `GPU_ONLY` transient upload pages (`VERTEX | INDEX | STORAGE | TRANSFER_DST | TRANSFER_SRC`) instead of creating a new transient `GraphBufferHandle` per call. Sub-allocated offsets SHALL honor at least `max(64, minStorageBufferOffsetAlignment)` when `STORAGE` is requested and at least `16` bytes otherwise. Consecutive `Upload()` calls targeting contiguous staging and destination byte ranges without an intervening non-copy pass SHALL coalesce into a single tail `BufferCopyPass` in `FrameGraphBuilder` without requiring callers to invoke an explicit flush before `Freeze()`.

#### Scenario: Hundreds of dynamic uploads stay well within graph and pool budgets
- **WHEN** a single frame issues more than 300 `Upload()` calls across `VERTEX`, `INDEX`, `STORAGE`, and `TRANSFER_SRC` usages (both consecutive and interleaved with passes)
- **THEN** uploads sub-allocate cleanly into a small number of shared transient pages with coalesced copy passes, succeed without hitting graph buffer/pass limits, and read back exact uploaded bytes across Vulkan and DX12

#### Scenario: Copy from sub-allocated upload buffer
- **WHEN** a caller uploads data with `TRANSFER_SRC` and copies from the returned `{buffer, offset, size}` into an image via `BufferImageCopyPass`
- **THEN** the non-zero `offset` and exact byte range are preserved and content analysis accepts and executes the copy identically to dedicated buffers

### Requirement: Allocation-lean whole-block parameter materialization and O(1) image resolution

`PassResourceBindings::ApplyTransaction` SHALL track candidate sets via a 32-bit `setMask` instead of allocating per-parameter `std::set` containers, cache `ShaderCpuSchema` uniform-plan lookups without copying and sorting field strings on every draw, and pack whole-block `UniformData` writes directly via the cached uniform plan without unpacking and repacking through nested `std::map<std::string, ShaderDataValue>` trees. `FrameComposer::ResolveImage` SHALL resolve `Image*` handles in O(1) time via a hash index rather than linearly scanning `FrameComposer::images`.

#### Scenario: Whole-block fast path matches named field override semantics
- **WHEN** identical uniform values are written through `PassResourceBindings::UniformData` versus individual named `Data()` overrides (including mixed whole-block and named-override sets)
- **THEN** both paths produce identical GPU uniform bytes and reject invalid/missing bindings identically

### Requirement: Configurable persistent image final layout

`FrameComposer::ImportPersistentImage` SHALL accept an optional `ImageLayout finalLayout` parameter defaulting to `ImageLayout::SHADER_READ_ONLY`, allowing existing callers to preserve prior transition semantics while enabling compute/storage persistent images to declare explicit final layouts such as `ImageLayout::GENERAL`.

#### Scenario: Default and explicit persistent final layout
- **WHEN** a caller imports a persistent image without specifying `finalLayout` versus specifying `ImageLayout::GENERAL`
- **THEN** the default import transitions to `ImageLayout::SHADER_READ_ONLY` and the explicit import transitions to `ImageLayout::GENERAL`
