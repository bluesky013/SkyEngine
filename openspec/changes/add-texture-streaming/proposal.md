## Why

The Aurora production scene path currently reads every mip of a texture on the bridge thread and uploads the full mip chain the first time the texture is used. Residency is all-or-nothing, there is no texture LOD/prefetch/eviction, and the scene path cannot consume the BC7/ASTC products that the image cook already emits. Large worlds therefore pay unbounded GPU memory and main-thread I/O spikes even though products already store per-mip slices and `AssetBase::ReadBulk` can read arbitrary byte ranges.

## What Changes

- Add a texture streaming/residency subsystem in the Aurora adaptor that derives the desired texture set and mip level from view focus, real UV/world-area texel density, object-transform-corrected projection, hysteresis and explicit streaming priorities.
- Bake per-submesh `uvArea`/`localSurfaceArea` for the default UV0 in local space into the mesh product and correct for object scale at runtime (uniform exactly, non-uniform area-weighted), so density stays valid for scaled instances. Shaders/materials may override the UV channel or density through an extensible hint instead of a closed enumeration.
- Stream texture payloads with off-tick, budgeted, priority-ordered reads; apply results on the main thread; drop stale results and release unneeded textures through the existing `ResourceCatalog`.
- Add a device memory budget query to the RHI and derive a default resident GPU cap from available memory (with a configurable override and platform fallback). Enforce the cap as a hard ceiling; evict least-recently-used unpinned textures with hysteresis and defer admission instead of exceeding it.
- Reserve an adaptor-side `ITextureResidencyBackend`/`ResidencyGranularity::PAGE` seam so a separate virtual-texturing change can add sparse paging without rewriting the desired-set, priority, budget or catalog policy.
- Extend texture resource identity and bindings with an explicit residency/mip range (`RasterImageView`) so a resident low-resolution version can be sampled while a higher-resolution version streams in, and so samplers cannot read uninitialized mips.
- Consume compressed BC7/ASTC products in the production scene path with block-aware sizes, uploads and FrameGraph analysis instead of rejecting them.
- Extend the cooked image product with streaming metadata (`streamingPriority`, `alwaysResident`, `mipBias`, `fallbackMip`, block row/slice pitch) and an optional low-resolution fallback variant, with a version bump and migration.
- Refine the renderer/resource contract from whole-version residency to "complete for the requested residency level", with deterministic fallback/upgrade ordering.
- Add streamer statistics and CVars (resident bytes, pending reads/uploads, evictions, deferrals, pool pressure) for diagnostics and tuning.
- Explicitly defer true partial-mip residency/virtual texturing to a separate VT change. This change reserves the `ITextureResidencyBackend`/`ResidencyGranularity::PAGE` seam and the RHI memory query; VT remains blocked on sparse/tiled image support in `aurora-rhi-core`.

## Capabilities

### New Capabilities

- `texture-streaming`: Runtime texture residency manager, desired-set and mip-selection policy, asynchronous priority prefetch, budgets/eviction, staged residency, statistics and configuration.

### Modified Capabilities

- `aurora-renderer`: Production scene path accepts compressed BC7/ASTC image products, binds an explicit resident mip range, and falls back/upgrades deterministically; residency means complete for the requested level.
- `aurora-resource`: Texture resource/atlas and byte-size semantics support block-compressed formats, residency levels and mip-range views without relaxing GPU_ONLY ownership.
- `aurora-cook`: Image products carry streaming metadata and an optional low-resolution fallback; per-slice pitch is block-aware and consumed consistently at runtime.
- `aurora-mesh-cook`: Mesh products bake local-space UV/world-area density inputs per submesh with a version bump.
- `aurora-adaptor`: Mesh texel density is combined with texture resolution and corrected by the object transform; the residency backend seam (`WHOLE_TEXTURE` now, `PAGE` reserved) lives here.
- `aurora-rhi-core`: Device exposes a low-frequency memory budget/usage query for the streaming cap; sparse binding remains unimplemented until the separate VT change.
- `asset-async-executor`: Streaming bulk reads can be priority-ordered and dropped/cancelled without blocking the loader or cook pools.

## Impact

- Aurora RHI: `Device`/`DeviceMemoryInfo` and the Vulkan/DX12/Metal backend queries; no sparse image implementation in this change.
- Aurora adaptor: `RenderSceneBridge`, `SceneAssetSource`, `SceneImageConversion`, material image binding, streaming manager, `ITextureResidencyBackend`/whole-texture backend, memory-cap derivation and host configuration.
- Aurora core renderer: `RenderResourceTypes`, `RenderRasterData`, `ResourceCatalog`, `ResourceUploader`, `PreparedScene`/material binding, resource statistics.
- Aurora cook: `AuroraImageBuilder`, `ImageAssetData`, `ImageAssetWriter`, image presets; `AuroraMeshBuilder`, `MeshAssembler`/`MeshAssetWriter`, `MeshAssetData` v7.
- Aurora adaptor mesh path: `SceneAssetSource` resolved-mesh density cache and per-instance transform correction.
- Aurora pipeline/shader binding: block-compressed format validation, `RasterImageView` propagation, sampler LOD clamping.
- Framework assets: bulk-read scheduling and product snapshots used by streaming.
- Tests and docs: adaptor/renderer/cook/upload tests, streaming tests, `docs/aurora/` and asset-pipeline documentation.

## Dependencies

- Mesh v7 builds on the v6 independent-Skin baseline owned by `add-skeletal-animation-workflow`; confirm that change is archived/merged or rebase the version bump.
- Virtual texturing is a separate change: this change reserves `ITextureResidencyBackend`/`ResidencyGranularity::PAGE` and adds the RHI memory query; VT is blocked on sparse/tiled image support in `aurora-rhi-core` and will be proposed separately.
- `aurora-cook-schema-layering` may relocate the image/mesh schemas; the new fields stay in the shared schema types so the move remains mechanical.

## Non-goals

- No sparse/tiled image allocation, page table, sampler feedback or VT backend implementation in this change; only the reserved `PAGE` seam. Virtual texturing is a separate change, blocked on the `aurora-rhi-core` sparse/tiled capability.
- No streaming of always-resident UI textures, font atlases, icons or tiny textures; they remain fully resident.
- No source/asset hot reload, new plugin or second renderer hierarchy.
- No change to product UUID identity or bundle mount ordering beyond the fields needed for streaming.
- No per-pixel texel-density texture, no world-space density bake and no per-cluster density in this change; density inputs stay per-submesh/local-space with a default UV0 and an extensible shader/material override.
- No sampler-feedback or GPU-driven page selection in the first slice; CPU view-driven selection only.
