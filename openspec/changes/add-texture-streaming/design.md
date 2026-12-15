## Context

Aurora's production scene path currently resolves a material texture by UUID, then `SceneImageConversion.cpp:ConvertSceneImage` validates the product, reads **every** mip/ layer through `AssetBase::ReadBulk` on the bridge thread, and publishes one `RenderResourcePayload`. `ResourceUploader` already chunks uploads under `ResourceUploadLimits`, but it creates the full-size image (`mipLevels`, `arrayLayers`) on the first chunk, and `ResourceCatalog::AdoptResident` accepts only a complete version. Residency is therefore all-or-nothing per texture: every referenced texture stays resident for the process lifetime unless the asset is explicitly released.

At the same time the substrate needed for streaming already exists:

- Cooked products store per-mip/per-layer slices (`ImageAssetData`, `ImageSliceHeader{offset,size,mipLevel, layer,depth}`) and runtime bulk reads are range-based (`AssetBase::ReadBulk`).
- `ResourceUploader` supports partial `initializedRanges`/`initializedRegions`, per-frame/inflight byte budgets and defer reasons.
- RDG sampled bindings support explicit mip/layer views (`RasterImageView`), already honoured by the Vulkan/DX12 compilers.
- Terrain/vegetation/navigation streaming already use focus-driven paging, hysteresis, off-tick prefetch, per-tick apply budgets and dropped stale results.
- The image cook already produces BC7 (`tex_pc`) and ASTC (`tex_mobile`) products, but the production scene path rejects anything except `RGBA8_UNORM`, `RGBA8_SRGB` and `RGBA16_SFLOAT`.
- Mesh products already carry interleaved position/UV attributes, an index bulk and per-submesh material slots (`MeshAssetData` v6), so UV/world surface areas can be derived without new geometry data.

Constraints:

- Aurora is foundation. Streaming orchestration that needs `AssetManager`, UUID products and project settings belongs in `engine/aurora/adaptor`; `engine/aurora/core` must not depend on Framework or plugins.
- The RHI has no sparse/tiled image model. `DeviceFeature::sparseBinding` exists but is never set, `Image::Descriptor` has no sparse flag, and all three backends allocate images non-sparsely. True partial-mip residency cannot save GPU memory today.
- The RHI exposes no device memory budget/usage query, so the resident cap is currently guessed. Native sources exist: Vulkan heap properties/VMA budget, DX12 `IDXGIAdapter3::QueryVideoMemoryInfo`, Metal `recommendedMaxWorkingSetSize`/`currentAllocatedSize` (with an iOS fallback).
- Products are immutable generations. Streaming must pin a product snapshot so a background read never mixes generations.
- Main-thread ownership is fixed: asset worker results are merged on the main thread; GPU objects and caches are owned by the renderer coordinator.

## Dependencies

- `add-skeletal-animation-workflow` (active) owns the Mesh v6 independent-Skin schema. This change's Mesh v7 density fields build on that baseline: land it after that change is archived/merged, or rebase the version bump and fields if the baseline moves.
- `aurora-cook-schema-layering` is an unscheduled debt record that may relocate `ImageAssetData`/`MeshAssetData` out of the adaptor. Keep the new fields in the shared schema type so a later relocation stays mechanical.
- Virtual texturing is a separate change, not part of this one. This change reserves the `ITextureResidencyBackend`/`ResidencyGranularity::PAGE` seam and the RHI memory query; VT remains blocked on sparse/tiled image support in `aurora-rhi-core` and will be proposed separately.

## Goals / Non-Goals

**Goals:**

- Bound texture GPU residency by a configurable budget instead of keeping every referenced texture resident.
- Choose the desired texture quality from view focus, real UV/world-area texel density and object-transform-corrected projection, with hysteresis and explicit priorities.
- Stream payload reads off the bridge thread under CPU-read, staging/inflight and GPU-resident budgets, applying results on the main thread.
- Publish a small fallback quality first, upgrade deterministically, and never sample uninitialized mips.
- Consume compressed BC7/ASTC products with block-aware sizes, uploads, validation and FrameGraph analysis.
- Expose statistics and CVars for production tuning.
- Leave an explicit, minimal seam for a later sparse/virtual-texturing change without reworking this change.

**Non-Goals:**

- Sparse/tiled images, software virtual-texture atlas, page tables, indirection or GPU sampler feedback. These need a separate `aurora-rhi-core` capability change.
- Streaming UI textures, font atlases, icons and tiny textures; they stay fully resident.
- Runtime source hot reload, a second renderer hierarchy, or a new plugin.
- Changing product UUID identity, bundle mount order or cook dedup semantics beyond additive streaming metadata.
- Occlusion-driven or GPU-driven selection in the first slice.

## Reference Engine Survey

| Engine | Mechanism | Lesson for SkyEngine |
|---|---|---|
| Unreal Engine | Texture streaming manager computes a required mip from screen size, texture groups and `StreamingDistanceMultiplier`; a streaming pool bounds loaded mips; `NeverStream` opts out; Virtual Texture adds page table + indirection + feedback. | Required mip must be driven by projected texel density, not distance alone. Budget and opt-out classes are essential. VT is a separate tier. |
| Unity | Mipmap Streaming with a `StreamingController` memory budget, per-texture `streamingMipmapsPriority`, and an explicit "mip maps are not all resident" contract; Virtual Texturing is separate/experimental. | A per-texture priority plus a global budget is enough for a first shipping slice; sampling must be clamped to resident mips. |
| O3DE / CryEngine | Texture streaming pool (`r_TexturesStreaming`), per-texture streamable flag, async IO, mip-level loading, explicit pool pressure stats. | Separate IO and GPU budgets, expose pool pressure, make streamability per asset. |
| id Tech / RAGE | MegaTexture / virtual texturing with one large page file and CPU/GPU page cache. | True out-of-core residency requires a page abstraction; do not fake it with whole-image uploads. |
| Frostbite (public talks) | Job-based streaming with texture pools and latency hiding. | Reads must be jobs with priorities and dropped stale results, not blocking loads. |
| Graphics APIs | D3D12 reserved/tiled resources + sampler feedback; Vulkan sparse binding/residency (`VK_KHR sparse`); Metal sparse textures. | Sparse support is backend-specific and must be a separate RHI decision. The first slice must work without it. |

The shared conclusion across engines: (1) required quality from projected texel density, (2) a hard resident budget with priority-based eviction, (3) a low-resolution fallback for latency, (4) asynchronous IO with main-thread application, and (5) true partial-tile residency only on sparse-capable APIs.

Two further observations shape the remaining decisions:

- **Async IO:** UE uses an async loading/IoStore path plus a render-asset streaming manager; Unity uses `AsyncReadManager`/IO workers; O3DE/CryEngine uses a dedicated streaming IO thread. None runs bulk texture reads on the generic asset-loader thread. SkyEngine should therefore use a dedicated streaming lane with its own concurrency/reserved capacity (D6), not a priority queue in front of header loading.
- **Density granularity:** UE, Unity and O3DE select texture quality per texture using primitive bounds, texture groups/priorities and screen size, not per-cluster UV density. A per-submesh UV/world-area density (D12) is already more accurate than those; per-cluster data is deferred until measured error justifies its cook/runtime cost.
- **Memory cap:** UE (`r.Streaming.PoolSize`), Unity (streaming memory budget) and O3DE (texture pool) all enforce explicit caps, and engines derive defaults from adapter/heap memory where the API permits. SkyEngine follows the same model: query device memory, derive a default cap, and keep a project override (D13).

## Decisions

### D1: Streaming orchestration and projection live in the core renderer, with additive adaptor source registration

`TextureStreamingManager`, policy, backend and CVars live under `engine/aurora/core/src/renderer/streaming/` and are owned by `RendererRuntime` (the render/CPU coordinator thread). `RenderSceneBridge` in the adaptor performs no view/camera projection; it only appends newly discovered `StreamingTextureSource` entries (pinned `read` callbacks and revision metadata from `SceneAssetSource`) into `FramePacket::streamingSources`, while `ConvertSceneMesh` carries per-submesh density metadata in `RenderResourceMetadata::subMeshDensities`. Inside `RendererRuntime::QueuePreparedFrame`, candidate texel-density projection runs directly over the frustum-culled `PreparedFrame::views` (unifying main `editorCamera`, `CameraComponent`, and `budgetExempt` preview views). `WholeTextureResidencyBackend` replaces older revisions per base texture identity without wiping sibling bridges, releases evicted textures before admitting new requests, and defers `BudgetRegistry::Release` until `ResourceCatalog::Prune` confirms GPU retirement (`ConfirmRetired`).

**Why:** the render thread already owns all active views, viewport extents, frustum-culled visible draws, materials, mesh densities, and the `ResourceCatalog`/`BudgetRegistry` lifecycle; computing candidates from `PreparedFrame` avoids main-thread re-traversal, works uniformly across editor and preview multi-bridge hosts, and keeps VRAM accounting synchronized with true GPU retirement.

**Alternatives:** main-thread per-bridge `StreamingFrameInput` snapshots (rejected: breaks when views bypass `RenderSceneBridge::Camera()` such as Sandbox's `editorCamera`, and clobbers candidates/sources when multiple bridges share a `FramePacket`); adaptor/main-side manager (rejected: wrong ownership and per-bridge worker pools); a scene plugin subsystem (rejected: duplicates asset/GPU ownership and crosses plugin boundaries).

### D2: Desired quality is derived from projected texel density

For each streamable texture used by a visible draw, compute a per-submesh texel density from real geometry data, then project it:

```
localDensity     = sqrt(uvArea * textureTexelArea / localSurfaceArea)   // texels per local unit
worldDensity     = localDensity / scaleFactor(objectTransform, surfaceNormal)
projectedDensity = worldDensity * worldUnitsPerPixel(distance, projection, viewport)
requiredMip      = clamp(floor(log2(projectedDensity / targetTexelsPerPixel)) + mipBias,
                         0, mipLevels - 1)
```

`uvArea` and `localSurfaceArea` come from the submesh (D12); `textureTexelArea` is the effective texel area of the texture (atlas sub-rect aware). A texture referenced by several visible submeshes uses the **finest** required mip (minimum) among them for quality, while screen coverage weights its streaming priority. Frustum/distance culling is only an early reject; it does not decide the mip. Hysteresis applies on the way down (upgrade immediately, downgrade only after the coarser level is required for `downgradeFrames`).

**Why:** real UV/world area is materially more accurate than a bounds approximation, and projected texel density is the metric established engines converge on. The accuracy gain comes from using UV data, not from being offline: computing the same integral at cook or at load yields the same value; baking only moves the cost.

**Alternatives:** bounds-only approximation (rejected as default; retained as a fallback when UV0 is unavailable); fixed distance bands (rejected: resolution/projection-dependent); CPU raycast/occlusion (deferred).

### D3: Residency levels are explicit and versioned

Introduce `ResidencyLevel { UNLOADED, FALLBACK, FULL }` ordered `UNLOADED < FALLBACK < FULL` (plus an internal `EVICTING`). A `FALLBACK` version is a genuinely smaller image: source mip levels `[k, N)` rebased to `[0, N-k)` with extent `width >> k`, `height >> k`. `FULL` is the complete chain. There is no arbitrary resident mip range: a version is always a complete chain starting at texture mip 0.

`RenderResourceKey` gains a `residency` field defaulting to `FULL`; `RenderImageLayout` describes the exposed complete chain (`mipLevels`); no arbitrary source mip base is carried. Residency is part of the version identity but not part of the compatibility match: the catalog matches product/revision/usage-variant/device-epoch and then orders candidates by the ordered level. `ResourceCatalog::Select` picks the highest compatible resident version, preferring one that meets or exceeds the request (`FULL` before `FALLBACK`); if none meets it, it uses the highest lower level while the requested version uploads.

**Why:** without sparse resources, a smaller image is the only way a fallback actually saves memory and first-display time. It also gives deterministic fallback/upgrade semantics.

**Alternatives:** upload only coarse mips into the full image (rejected: same allocation, no memory saving, uninitialized-mip risk); sparse (deferred).

### D4: Bind an explicit resident mip range and clamp sampling

Carry the resident mip range from `RenderMaterialImage` through graph import into the `RasterImageBinding` used by the raster draw; `PassResourceBindings::Image` can already express an explicit `RasterImageView`. The scene feature binds the view for the resident version. Sampler `maxLod` is clamped to `residentMipCount - 1` (cached per-residency sampler variants) so a shader cannot sample an uninitialized mip even if material LOD logic is wrong.

**Why:** exposing a partial chain is only safe if the sampler cannot reach beyond it. RDG already carries `RasterImageView`, so this reuses existing machinery. UE/Unity clamp quality through sampler/mip state as well; a cached `maxLod` variant is the direct equivalent and its key space is small (one per resident mip count per base sampler).

**Alternatives:** rely on material authors (rejected: unsafe); clamp in shader (rejected: per-material churn, still needs a uniform).

### D5: Compressed products are first-class in the scene path

Replace the narrow `RenderImageFormat` enum in the scene resource path with the RHI `PixelFormat` plus block-aware helpers (`GetImageFormatInfo`, `GetImageRowPitch`, `GetImageSlicePitch`). `RenderImageByteSize`, `RenderImageLayout`, `ConvertSceneImage`, `FrameGraphAnalysis` image-copy validation and `ResourceUploader::PlanImageChunk` become block-aware. `ResourceUploader` creates the image with the product format and block row pitch.

**Why:** cook already emits BC7/ASTC; rejecting them is a correctness gap and streaming without compression wastes bandwidth and memory. A second format enum would duplicate RHI knowledge.

**Alternatives:** keep `RenderImageFormat` and add BC7/ASTC entries (rejected: duplicate table, drift).

### D6: Async reads use a dedicated, prioritized streaming path

Add a streaming read task type that runs on an `AssetExecutor` streaming lane with its own concurrency limit and reserved capacity, and reads one texture's needed slices per task. The lane SHALL NOT occupy the last loader worker needed for header deserialization; if measurements show contention, split a small dedicated pool. Reads across textures run in parallel; reads of one texture stay serialized on its pinned bulk stream. Results carry the pinned product snapshot and requested residency; the main thread drops results whose desired level/version changed before applying. In-flight work is never preempted; already-running reads are allowed to finish and their result is discarded.

Aurora core does not own threads or depend on `Framework`: it defines `IStreamingReadScheduler` (`Submit(priority, task)` / `WaitAll`), and `WholeTextureResidencyBackend` takes an injected scheduler (null runs reads inline for tests). The adaptor, which already links `Framework`, injects `AssetExecutorStreamingScheduler`, a thin bridge to the lane. The renderer receives it through `RendererInitInfo::streamingScheduler`, so no core-layer thread pool is ever created.

**Why:** UE, Unity and O3DE all keep bulk texture IO off the generic loader path; reusing the loader pool without a reservation would let a large streaming read delay asset headers. A dedicated lane with reserved capacity keeps one task interface without duplicating the whole executor, and matches the terrain precedent for priority + drop-at-apply.

**Alternatives:** synchronous bridge-thread reads (current, rejected); a separate thread pool by default (rejected: duplicate infrastructure; reconsider only if the measured lane still starves headers).

### D7: Separate budgets and LRU eviction

Budgets: `readBytesPerFrame`, `maxConcurrentReads`, `uploadBytesPerFrame`/`inflightBytes` (reuse `ResourceUploadLimits`), `residentGpuBytes` (a hard, per-project/per-platform configurable cap), `createsPerFrame`, `maxResidentTextures`. Eviction selects unpinned versions that are no longer desired (`desiredLevel == UNLOADED`) or over-quality (`level > desiredLevel`), ordered by `lastUsedFrame`, then lowest priority, then largest reclaimable bytes. It never evicts the only compatible version currently satisfying a visible draw. A version is protected while it has frame pins, is uploading, is newer than `minResidentFrames`, or is marked always-resident. Release goes through `ResourceCatalog::Release`; actual removal still waits for pins/GPU retirement.

**Why:** one budget cannot distinguish IO stalls from GPU pressure. UE's `r.Streaming.PoolSize`, Unity's streaming memory budget and O3DE's texture streaming pool are all explicit configurable caps; this design uses the same hard cap plus LRU on unpinned versions, matching established engines and the existing catalog lifecycle.

**Alternatives:** rely on driver memory pressure (unpredictable); evict on every over-budget frame (thrashing).

### D8: Streaming metadata lives in a versioned image product

Bump `ImageAssetData` from version 2 to version 3 and add exactly: `streamingPriority`, `alwaysResident`, `mipBias`, `fallbackMip` (start of the fallback tail; 0 means no fallback, otherwise `>= 1`), and per-slice block-aligned `rowPitch`/`slicePitch`. Keep `uint32_t` slice offsets but validate product size < 4 GiB with an explicit error. Update `AuroraImageBuilder`/`ImageAssetWriter` and reject version 2 with a clear recook error.

**Why:** the runtime needs priority and block pitch without re-deriving format rules; version-bumping is the existing product contract.

**Alternatives:** sidecar streaming manifest (rejected: extra IO and lifetime); infer pitch from `PixelFormat` at runtime (still needed, but storing it catches cook/runtime drift).

### D9: Always-resident classes and opt-outs

Textures used by UI, font atlases, icons, small textures under a size threshold, lookup tables, engine/default materials and assets explicitly marked `alwaysResident` bypass streaming and are loaded through the existing full-payload path. Assets may declare `alwaysResident`, `streamingPriority` and `mipBias` in the image product; invalid hints fall back to defaults. A shader/material integration may also supply the extensible UV-channel/density hint from D12, but this change adds no fixed material schema or editor UI for it; the resolver accepts the hint when present and otherwise uses UV0.

**Why:** streaming tiny/UI textures adds latency and bookkeeping for no gain; explicit opt-outs are needed for correctness (e.g. lookup tables).

### D10: Statistics/config are observable and reflection-driven

Add `TextureStreamingConfig` and `TextureStreamingStats` (resident bytes, budget, fallback/full counts, pending reads/uploads, evictions, dropped stale results, deferrals, worst read latency). Config is registered as a reflected object with `CommonPropertyKey` metadata and edited through the generic reflected form; runtime CVars mirror the important knobs. Stats are exposed to the editor debug overlay.

**Why:** streaming is a tuning problem in production; repo rules require config UI through reflection, not bespoke forms.

### D11: Quality tiers remain a packaging concern

Selecting `tex_pc`/`tex_mobile`/`tex_low` stays bundle-mount selection. Streaming works on whatever bundle is mounted. The manager validates that the mounted product's format is supported by the device (e.g. ASTC on DX12 is rejected explicitly). Runtime quality switching is out of scope for the first slice.

**Why:** avoids conflating a runtime streaming policy with distribution packaging; the existing first-match bundle rules stay intact.

### D12: Texel-density inputs are baked in local space and corrected by the object transform

The mesh cook SHALL bake, per submesh, `uvArea` (sum of triangle UV0 area in the unit square), `localSurfaceArea` (sum of triangle area in mesh-local space) and a validity flag into `MeshAssetData` version 7. The values are resolution-independent and remain in local space; world-space density SHALL NOT be baked because one mesh is instanced at different positions and scales.

- **Texture combination:** for each referenced texture that samples UV0, `localDensity = sqrt(uvArea * textureTexelArea / localSurfaceArea)`. The same texture may be used by several submeshes with different density; streaming uses the finest required level among visible uses.
- **Transform correction:** for a surface patch with normal `n`, world area scales by `sqrt(|det M| * |M^-T n|)`, so `worldDensity = localDensity / scaleFactor`. Uniform scale `s` gives exactly `s` (required mip shifts by `log2(s)`). Non-uniform scale uses the area-weighted mean normal of the submesh. Under uncertainty the streamer chooses the conservative (finer) result rather than blurring. Non-finite or zero scales use the bounds fallback and report a diagnostic.
- **UV sets:** the default is a single UV set (UV0). This is not a closed UV-set enumeration: a shader/material may declare a custom UV channel or density scale through an extensible hint, and absent a hint the engine uses UV0. Textures that do not use UVs at all (LUTs, triplanar, procedural, decals) use the hint or the bounds fallback.
- **Fallback:** a product without a valid bake or UV0 (procedural geometry) uses the bounds-based approximation and reports a one-time diagnostic per mesh.
- **LOD geometry:** density is baked from the base submesh. If generated LODs change UV/world area materially, their draws use the bounds fallback (or a later per-LOD bake) rather than assuming the base density.
- **Accuracy caveats:** a per-submesh average cannot represent non-uniform UV scaling, mirrored/overlapping UVs or atlas sub-rects exactly; asset hints refine those cases. Per-cluster density is explicitly out of scope for this change and is revisited only if measured error justifies the extra cook/runtime data. Skinned/morphed meshes use rest-pose density plus a runtime bounds correction. Terrain/vegetation/procedural UVs use analytic or explicit density. Cube/array/3D textures and terrain layer arrays do not have a meaningful submesh UV0 density and use explicit hints, analytic density or bounds.
- **Precision/determinism:** accumulate areas in double precision in a fixed triangle/index order and store validated float values so repeated cooks are stable.
- **Cost:** the bake is cheap at cook time and removes runtime vertex decoding; per-instance correction is a scalar/3x3 evaluation per visible submesh.

**Why:** real UV/world area is materially more accurate than bounds, while local-space storage stays valid under instancing. Baking is a load-time optimization; the accuracy comes from using UV data, not from being offline.

**Alternatives:** bounds-only (rejected as default; retained as fallback); world-space bake (rejected: instances and dynamic scale); compute at load from the mesh bulk (rejected for this change: costs load CPU and is unnecessary once products are recooked); per-pixel density or GPU feedback (deferred to the VT change); per-cluster density (deferred until measured error justifies it).

### D13: The resident cap is derived from device memory with a configurable override

Add `DeviceMemoryInfo { valid, budgetBytes, usageBytes, availableBytes, isUnifiedMemory, source }` and a low-frequency `Device::QueryMemoryInfo()` to the RHI. Backends fill it from native sources:

- **Vulkan:** `VK_EXT_memory_budget` when available, else VMA heap budgets / `VkPhysicalDeviceMemoryProperties` plus current allocation usage. `available = budget - usage` when both are known, otherwise the device-local heap size.
- **DX12:** `IDXGIAdapter3::QueryVideoMemoryInfo(DXGI_MEMORY_SEGMENT_GROUP_LOCAL)`; fall back to `DXGI_ADAPTER_DESC1::DedicatedVideoMemory` when the budget query is unavailable.
- **Metal:** `recommendedMaxWorkingSetSize` and `currentAllocatedSize` where available; on iOS where the working-set API is unavailable, use `os_proc_available_memory()` or a conservative fraction of system memory.
- Unsupported/invalid queries return `valid = false`; the streamer then uses the configured platform default and reports the cap source.

Derivation:

```
if residentCapOverrideBytes > 0:       cap = override
else if memoryInfo.valid:              cap = min(clamp(availableBytes * fraction, minCap, maxCap), availableBytes)
else:                                  cap = platformDefault              // 512 MiB desktop / 128 MiB mobile

fraction      = isUnifiedMemory ? 0.25 : 0.5
minCap        = 128 MiB desktop / 64 MiB mobile
maxCap        = 75% of memoryInfo.budgetBytes (when valid)
refresh       = startup, device restore, or every 600 frames
```

The cap is a hard ceiling (D7) and a ceiling only, not a target. The query runs at startup, on device restore, and at `memoryQueryIntervalFrames` (default 600), never per frame; the last valid snapshot is reused. The project may set an explicit override for predictable content budgets, and stats expose `memorySource`, `budgetBytes`, `usageBytes` and `availableBytes`.

**Why:** a fixed per-platform cap is wrong across 4 GB mobile, 8 GB integrated and 24 GB discrete devices. Querying available memory and keeping a configurable override matches UE/Unity/O3DE and keeps the hard-cap guarantee.

**Alternatives:** static cap only (rejected: wrong across devices); percentage of total memory without a query (rejected: ignores current usage/UMA); query every frame (rejected: driver query cost and noise).

### D14: Reserve a residency-backend seam for a separate virtual-texturing change

Split the streamer's policy from the residency mechanism with a core-renderer `ITextureResidencyBackend`:

```
struct ResidencyRequest {
    RenderResourceKey key;
    ResidencyLevel   desiredLevel;
    uint32_t         requiredMip;
    uint32_t         priority;
};

enum class ResidencyGranularity { WHOLE_TEXTURE, PAGE }; // PAGE reserved

class ITextureResidencyBackend {
    virtual ResidencyGranularity GetGranularity() const = 0;
    virtual bool Request(const ResidencyRequest &request) = 0;
    virtual void Release(const RenderResourceKey &key) = 0;
    virtual void Tick(...) = 0;
    virtual TextureStreamingStats GetStats() const = 0;
};
```

`WholeTextureResidencyBackend` implements this change (fallback/full images through the catalog). A future `VirtualTextureResidencyBackend` implements `PAGE` with sparse images/page tables and no change to the desired-set policy, priority, budget or catalog contract. This change does not create sparse images: `DeviceFeature::sparseBinding` stays false and `Image::Descriptor` remains non-sparse. The RHI sparse seam (`DeviceFeature::sparseBinding`, sparse image creation/binding) is implemented by the separate VT change; a `ResidencyGranularity::PAGE` backend is the reserved adaptor seam. `TextureStreamingStats` exposes the active granularity so tests and the editor can see which backend is running.

**Why:** virtual texturing changes residency granularity, page tables and RHI allocation, not the camera/budget policy. A backend seam keeps the VT change additive and lets this change ship without sparse support.

**Alternatives:** hard-code whole-texture logic into the manager (rejected: VT would rewrite it); implement a dormant page backend now (rejected: unverified dead code and schema churn); put the seam in core (rejected: adaptor owns asset/GPU orchestration).

Texture memory pooling is deferred to the same VT change. This change relies on VMA/D3D12MA suballocation and per-texture Metal allocation; it does not add an image/heap pool. The VT change will add an RHI `TextureMemoryPool`/`IImagePool` (layout buckets, reuse after GPU retirement), a streaming upload ring, and the resident slot/page pool that avoids per-texture image creation. Keeping pooling with sparse avoids two allocation owners and lets the page pool and physical slots share one budget.

### D15: Fallback is a smaller complete image with fallback-first delivery

`FALLBACK` is a separate image containing a rebased coarse mip tail, not a partially uploaded full image. For source mips `[k, N)` the fallback image has extent `W>>k`, `H>>k` and `N-k` mips at levels `[0, N-k)`. Normalized UVs are unchanged, so no UV remap or sparse image is involved. Because each residency version is complete for its own chain, sampling cannot reach an uninitialized mip and the default sampler `maxLod` clamp is sufficient; no per-resident-pin `RasterImageView` or sampler variant is required for the P2 slice.

**Boundary selection (F1, runtime-derived):** choose the smallest `k` in `[1, N-1]` such that `RenderImageByteSize({W>>k, H>>k, N-k}) <= fullBytes * fallbackFraction` (default 1/16) and `W>>k >= minFallbackExtent` (default 64). If no `k` qualifies, the texture has no fallback. Block-compressed formats use the same block-aware `RenderImageByteSize`; there is no compressed-specific fallback path. F2 may move `fallbackMip`/`fallbackBytes` into the image product (v3) for cook/artist control.

**Fallback-first delivery:** when a texture first becomes visible and has a fallback, request `FALLBACK` first even if the desired level is `FULL`; bind it as soon as it publishes. Once fallback is resident, request `FULL` when still needed. `FULL` is published only when its complete chain is uploaded; the fallback remains bound during the upgrade. If `FULL` fails, fallback stays resident. If `FULL` is already resident and the desired level drops to `FALLBACK`, keep `FULL` (higher quality, already paid for) unless it becomes an eviction candidate under budget pressure.

**State machine:**

```
UNLOADED -> LOADING_FALLBACK -> RESIDENT_FALLBACK -> LOADING_FULL -> RESIDENT_FULL
     \              \                  |                  \               |
      \              +-> UNLOADED      +-> UNLOADED       +-> RESIDENT_FALLBACK
       +-> LOADING_FULL (no fallback)          (unload)          (full failure)
```

Upgrades are immediate; downgrade/unload use the existing `downgradeFrames`/`unloadFrames` hysteresis. Pending work is tracked per `(identity, residency)` so a fallback and a later full request do not collide.

**Catalog and binding:** residency remains part of the version identity but not of compatibility. `ResourceCatalog::Select` returns the highest compatible resident level (FULL before FALLBACK) so a FALLBACK request can use a resident FULL version and a FULL request can use a fallback while the full version uploads. `Freeze` resolves external material-image keys through `Select` and records the selected keys; `Prune` keeps those selected keys alive. Material image keys remain logical `FULL` keys; `PreparedRaster`/`SceneRenderFeature` resolve them by base identity (ignoring residency) against frozen pins rather than rewriting the material payload.

**Budgets:** `fallbackBytes` and `fullBytes` are counted separately. During upgrade both versions are resident, so admission uses `delta = fullBytes - fallbackBytes`; if the full version does not fit, keep the fallback and defer the upgrade. Fallback is released after the full version is adopted and the fallback's pins retire. A full version that is over-quality may be evicted under pressure; F2 may add in-place downgrade (load fallback, then release full) to avoid a one-frame gap.

## Architecture

```
World / Scene (main thread)
        │  views, transforms, mesh density, material texture UUIDs
        ▼
RenderSceneBridge ──► SceneAssetSource (DescribeTexture / pinned read)
        │  immutable StreamingFrameInput (sources, candidates, view, memory)
        ▼
FramePacket ──► CpuRenderCoordinator render thread
        │
        ▼
RendererRuntime::StreamingTick
        ├─ drain WholeTextureResidencyBackend completions
        ├─ TextureStreamingManager (policy + budget + hysteresis)
        ├─ WholeTextureResidencyBackend IO pool
        │     pinned product snapshot + ReadBulk + ConvertSceneImage
        └─ append ResourceCpuReady / releasedResources to the packet
        │
        ▼
ResourceCatalog ──► ResourceUploader (block-aware, budgeted)
        │
        ▼
PreparedRaster / SceneRenderFeature ──► selected FALLBACK/FULL image
        │
        ▼
ResourceCatalog::Release ◄── LRU eviction + hysteresis
```

Device::QueryMemoryInfo feeds the resident cap (override / fraction / fallback).
Streaming selection is still built on the main bridge in this slice; the manager, policy,
backend and IO pool run on the render/CPU coordinator thread. A render-owned parallel
selection lane is the next consolidation step.

Residency state machine per `(texture UUID, revision, deviceEpoch)`:

```
UNLOADED --request--> QUEUED --read done--> CPU_READY --admit--> UPLOADING --complete--> RESIDENT(level)
   ^                     │                      │                    │                         │
   │                     └── dropped stale ─────┘                    └── failed ──► FAILED   │
   └──────────────────────────── evict (unpinned, over budget) ───────────────────────────────┘
```

Upgrade path: `RESIDENT(FALLBACK)` remains bound while `FULL` uploads; `FULL` becomes resident only after complete; the fallback is released after the first frame that no frozen packet pins it.

## Policy Details

- **Required level:** `FULL` when `requiredMip <= fullMipThreshold`; otherwise `FALLBACK`; `UNLOADED` beyond `unloadRadius` or outside frustum for `unloadFrames`.
- **Priority:** `(requiredMip - residentMip) * screenCoverage * classWeight + recencyBonus` (mip deficit, not enum arithmetic); always-resident = maximum; prefetch (next ring) below immediate needs.
- **Transform correction:** evaluate `scaleFactor` per visible instance; uniform scale is exact, non-uniform scale uses the submesh area-weighted normal and falls back to the conservative finer result.
- **Hysteresis:** upgrade immediately; downgrade after `downgradeFrames`; unload after `unloadFrames` and radius margin.
- **View priority:** P1 uses one primary focus (main view); secondary/shadow views contribute at lower priority. Explicit per-view weights are a configuration extension.
- **Always-resident defaults:** UI/font/icon, textures below the size threshold, lookup tables and engine/default materials; a per-asset override can add more.
- **Read ordering:** required `FULL` upgrades first, then fallbacks, then prefetch; zero-priority stale entries cancelled before starting.
- **Fallback choice:** pick the smallest `k` such that fallback bytes <= `fallbackBudgetFraction` (default 1/16) of the full chain and `width >> k` still covers the coarsest useful screen size.
- **Budget defaults:** read 8 MiB/frame, 16 concurrent reads, resident cap from D13 (project override > device-memory fraction > platform fallback 512 MiB desktop / 128 MiB mobile), upload budgets from `ResourceUploadLimits`, `minResidentFrames = 30`. The cap is a hard ceiling; admission defers instead of exceeding it.
- **Eviction:** candidates are unneeded (`UNLOADED`) or over-quality (`level > desiredLevel`) unpinned versions; never evict the only version satisfying a visible draw. Protected: pinned/uploading/always-resident/min-age. If no candidate exists, defer new residency and record pressure instead of overshooting the budget.

## Data and Contract Changes

- `ImageAssetData` v3: `streamingPriority`, `alwaysResident`, `mipBias`, `fallbackMip`, per-slice `rowPitch`/`slicePitch`.
- `MeshAssetData` v7: per-submesh `uvArea`, `localSurfaceArea` and a validity flag; version mismatch returns a recook diagnostic. Procedural meshes without valid data take the fallback path.
- Streaming hint: optional extensible shader/material UV-channel or density override; default UV0, invalid/absent hint falls back with a diagnostic.
- RHI: `DeviceMemoryInfo` and `Device::QueryMemoryInfo()` with a `MemoryBudgetSource`; no per-frame query.
- Adaptor: `ITextureResidencyBackend`, `ResidencyRequest` and `ResidencyGranularity { WHOLE_TEXTURE, PAGE }`; `WholeTextureResidencyBackend` ships now, `PAGE` is reserved for the VT change.
- Stats: `memorySource`, `budgetBytes`, `usageBytes`, `availableBytes` and the active `granularity`.
- Resolved-mesh cache: per-submesh density inputs plus per-instance transform correction; no new GPU data.
- `RenderResourceKey`: add `ResidencyLevel residency = FULL`.
- `RenderImageLayout`: keep `mipLevels` as the exposed complete-chain count; block pitch fields. Fallback reads `[k, N)` and exposes `[0, N-k)`; no arbitrary mip range.
- Material image path: thread the resolved `RasterImageView` (baseMip/mipCount) from `RenderMaterialImage` through graph import into `RasterImageBinding`; `PassResourceBindings::Image` already carries an explicit view.
- `ResourceCatalog::Select`: prefer the highest compatible resident level; use a level at or above the request when available, otherwise the highest lower level. `AdoptResident` publishes the requested level; `Release` unchanged.
- `ResourceUploader`: create images for the exposed chain/level; block-aware chunk planning; counts fallback and full versions separately in the budget.
- Stats: `TextureStreamingStats` snapshot plus CVars, including density-fallback counts.

## Phased Delivery

**P0 - Compressed scene consumption (prerequisite).** Block-aware formats/layouts, `ConvertSceneImage`, `RenderImageByteSize`, FrameGraph image-copy validation, uploader chunking and image creation; tests with BC7/ASTC products.

**P1 - Whole-texture residency streaming.** RHI device memory query + cap derivation, Mesh v7 local-space density bake and transform-corrected projected selection, desired-set policy, whole-texture residency backend, streaming reads, budgets, LRU eviction, release through the catalog, stats/CVars, always-resident classes. This delivers the main memory bound.

**P2 - Staged fallback and mip-range binding.** Product v3 metadata + fallback tail, fallback image version, catalog fallback/upgrade ordering, `RasterImageView` propagation and sampler LOD clamp. Per-cluster density remains out of scope.

**P3 - Separate virtual-texturing change (not this change).** Sparse/tiled RHI images or a software VT atlas, page table/indirection and sampler feedback implement the reserved `PAGE` residency backend; they are blocked on sparse/tiled image support in `aurora-rhi-core` and will be proposed separately.

## Risks / Trade-offs

- [Compressed format work touches upload/validation hot paths] -> land P0 behind tests first, keep RGBA8 path unchanged, add explicit unsupported-format errors.
- [Product v3 and mesh v7 force a full recook] -> reject old versions with recook diagnostics; document the combined cutover; keep the editor on-demand cook path working.
- [A single per-submesh density scalar misrepresents non-uniform UVs or scale] -> take the conservative finer level and allow asset hints; per-cluster density is deferred until measured error justifies it.
- [UV0 is not the sampled UV set for some materials] -> accept the extensible shader/material UV-channel or density hint; absent a valid hint, fall back to bounds and report a one-time diagnostic.
- [Atlas sub-rects overestimate the needed resolution] -> scale `textureTexelArea` by the used sub-rect when known; per-material density hints are a documented extension point.
- [Generated LODs change UV/world area] -> use the bounds fallback for those draws until a per-LOD bake is justified by profiling.
- [Per-instance density evaluation adds prepare cost] -> evaluate only visible submeshes, cache by (mesh, transform) where stable, and profile the P1 budget.
- [Fallback plus full transient memory can exceed the budget during upgrades] -> cap fallback size at 1/16, count both versions in the resident budget, defer upgrades under pressure.
- [Streaming reads can starve asset header loads] -> dedicated lane with priorities and per-frame read budget; measure header latency in tests.
- [Sampler clamp variants can explode] -> cache one clamped sampler per `(baseSampler, residentMipCount)` and bound the cache.
- [LRU thrash on camera cuts] -> hysteresis, `minResidentFrames`, protected radius and per-frame eviction cap.
- [iOS/Android memory pressure is sharper than desktop] -> device-memory-derived cap plus a lower UMA fraction; fallback-first defaults; no ASTC on unsupported devices.
- [Device memory query is unavailable or under-reports] -> return `valid = false`, use the platform fallback unless an override is set, and expose the source in stats.
- [Auto-derived cap starves render targets or is too small] -> clamp to min/max, use a fraction of available rather than total, keep the project override, and monitor pressure/deferrals.
- [Frequent memory queries stall or add noise] -> query at startup/device restore and a low-frequency interval, reuse the last valid snapshot; never query per frame.
- [Thread/lifetime bugs with pinned snapshots] -> each read carries the pinned generation; applying validates revision/device epoch; late results are dropped, never applied.
- [VT seam leaks whole-texture assumptions into policy] -> keep desired-set/priority/budget in the manager and residency mechanism in `ITextureResidencyBackend`; test the seam with a fake `PAGE` backend without shipping sparse code.

## Migration Plan

1. Land P0 with compressed-format tests; existing RGBA8 products keep working.
2. Bump `ImageAssetData` to v3 and `MeshAssetData` to v7; rebuild image and mesh products together. v2/v6 products fail with explicit recook errors.
3. Verify `Device::QueryMemoryInfo` on Vulkan/DX12/Metal and the auto-derived cap; where the query is invalid or a deterministic budget is required, set the project override. The platform fallback remains active.
4. Enable streaming per project with a config flag; default off for existing projects until stats look healthy.
5. Enable fallback/full staged residency; verify sampler clamp and catalog fallback with the renderer tests.
6. Rollback: disable the streaming flag to return to full-payload loads; v3/v7 products remain readable by the non-streaming path because the new fields are additive. Rolling back to pre-change binaries requires recooking, so keep the clean product baseline until the change is accepted.

## Open Questions

- What hint syntax should a shader/material use to override the default UV0 channel or density (generic key/value pair vs typed optional field)?
- What min/max clamp and discrete/UMA fractions should ship as the default cap policy across desktop and mobile?
- The VT change will decide whether the fallback remains a separate image or becomes coarse pages in one sparse image; that is out of scope here.
